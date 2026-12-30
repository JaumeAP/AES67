# doctest lives once, at the root of the monorepo, and the root CMakeLists
# defines the target -- the core needs the same one, and two packages
# defining a target under the same name is an error. This branch is what
# makes the package still configure on its own, outside the tree.
if(NOT DEFINED AES67_DOCTEST_DIR)
    set(AES67_DOCTEST_DIR "${PROJECT_SOURCE_DIR}/../../external/doctest/doctest")
endif()
if(NOT EXISTS "${AES67_DOCTEST_DIR}/doctest.h")
    message(WARNING "${AES67_DOCTEST_DIR} is empty - run: git submodule update --init --recursive")
endif()
if(NOT TARGET doctest_headers)
    add_library(doctest_headers INTERFACE)
    target_include_directories(doctest_headers INTERFACE ${AES67_DOCTEST_DIR})
endif()

# The core's test support -- support/LoopbackSocket.h, support/SdpFixture.h,
# support/ToolProcess.h -- is reachable from every suite in this directory.
# It is the half of a test helper that is not about any one package, and it
# was three and four copies of itself before it moved there.
include_directories(${PROJECT_SOURCE_DIR}/../aes67-core/Tests)



# The parsers, fed what nobody wrote a test for: fuzz/FuzzDriverParsers.cpp.
# Not a CTest test -- the gate runs it under AES67_ANALYSE=1, in the sanitizer
# build, with an iteration count. -DAES67_LIBFUZZER=ON builds the
# coverage-guided form instead, for a clang that ships the runtime.
option(AES67_LIBFUZZER "Build the fuzz harness against libFuzzer" OFF)
add_executable(FuzzDriverParsers
    fuzz/FuzzDriverParsers.cpp
    ../NetworkEngine/RTP/SimpleRTP.cpp
    ../NetworkEngine/RTP/PCMCodec.cpp
)
target_include_directories(FuzzDriverParsers PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(FuzzDriverParsers PRIVATE aes67_net "-framework Accelerate")
target_compile_features(FuzzDriverParsers PRIVATE cxx_std_17)
if(AES67_LIBFUZZER)
    target_compile_definitions(FuzzDriverParsers PRIVATE FUZZ_LIBFUZZER=1)
    target_compile_options(FuzzDriverParsers PRIVATE -fsanitize=fuzzer)
    target_link_options(FuzzDriverParsers PRIVATE -fsanitize=fuzzer)
endif()

# Test: RTP Receiver
add_executable(TestRTPReceiver
    TestRTPReceiver.cpp
    ../NetworkEngine/RTP/RTPReceiver.cpp
    ../NetworkEngine/RTP/PCMCodec.cpp
    ../NetworkEngine/RTP/SimpleRTP.cpp
    ../Driver/AudioThreadPriority.cpp
    ../NetworkEngine/NetworkInterfaceDetection.cpp
)

target_include_directories(TestRTPReceiver PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestRTPReceiver PRIVATE aes67_net)

target_link_libraries(TestRTPReceiver PRIVATE doctest_headers)
target_compile_features(TestRTPReceiver PRIVATE cxx_std_17)

target_link_libraries(TestRTPReceiver PRIVATE "-framework Accelerate")

# Test: RTP Transmitter
add_executable(TestRTPTransmitter
    TestRTPTransmitter.cpp
    ../NetworkEngine/RTP/RTPTransmitter.cpp
    ../NetworkEngine/RTP/PCMCodec.cpp
    ../NetworkEngine/RTP/SimpleRTP.cpp
    ../Driver/AudioThreadPriority.cpp
)

target_include_directories(TestRTPTransmitter PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestRTPTransmitter PRIVATE aes67_net)

target_link_libraries(TestRTPTransmitter PRIVATE doctest_headers)
target_compile_features(TestRTPTransmitter PRIVATE cxx_std_17)

target_link_libraries(TestRTPTransmitter PRIVATE "-framework Accelerate")

# Test: a receiver, a sender and a clock that run out of memory while they
# start. On its own because it replaces operator new.
add_executable(TestStreamStart
    TestStreamStart.cpp
    ../NetworkEngine/PTP/PTPArbitrator.cpp
    ../NetworkEngine/PTP/PTPMaster.cpp
    ../NetworkEngine/PTP/CoreAudioClockSource.cpp
    ../NetworkEngine/PTP/AudioClockDeviceList.cpp
    ../NetworkEngine/RTP/RTPReceiver.cpp
    ../NetworkEngine/RTP/RTPTransmitter.cpp
    ../NetworkEngine/RTP/PCMCodec.cpp
    ../NetworkEngine/RTP/SimpleRTP.cpp
    ../Driver/AudioThreadPriority.cpp
    ../NetworkEngine/NetworkInterfaceDetection.cpp
)
target_include_directories(TestStreamStart PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestStreamStart PRIVATE aes67_net doctest_headers "-framework Accelerate"
    "-framework CoreAudio" "-framework CoreFoundation")
target_compile_features(TestStreamStart PRIVATE cxx_std_17)

# Test: PTP Clock
add_executable(TestPTPClock
    TestPTPClock.cpp
    ../NetworkEngine/PTP/PTPClock.cpp
    ../NetworkEngine/PTP/PTPDInterface.cpp
    ../NetworkEngine/PTP/PTPSlave.cpp
    ../NetworkEngine/PTP/PTPSlaveSockets.cpp
    ../NetworkEngine/PTP/PTPMaster.cpp
    ../NetworkEngine/PTP/PTPArbitrator.cpp
    ../NetworkEngine/PTP/CoreAudioClockSource.cpp
    ../NetworkEngine/PTP/AudioClockDeviceList.cpp
    ../NetworkEngine/NetworkInterfaceDetection.cpp
    ../Driver/AudioThreadPriority.cpp
)

target_include_directories(TestPTPClock PRIVATE
    ${PROJECT_SOURCE_DIR}
)
# AudioClockDeviceList/CoreAudioClockSource (pulled in via PTPArbitrator)
# call CoreAudio/CoreFoundation directly.
target_link_libraries(TestPTPClock PRIVATE
    "-framework CoreAudio"
    "-framework CoreFoundation"
)

target_link_libraries(TestPTPClock PRIVATE aes67_net)

target_link_libraries(TestPTPClock PRIVATE doctest_headers)
target_compile_features(TestPTPClock PRIVATE cxx_std_17)

# Test: device activation — whether the plug-in publishes a device at all.
add_executable(TestDeviceActivation
    TestDeviceActivation.cpp
    ../Driver/DeviceActivation.cpp
)

target_include_directories(TestDeviceActivation PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestDeviceActivation PRIVATE aes67_core)
target_link_libraries(TestDeviceActivation PRIVATE doctest_headers)
target_compile_features(TestDeviceActivation PRIVATE cxx_std_17)

# Test: the device itself, offline — see TestAES67DeviceOffline.cpp. It builds
# an aspl::Context with no host, the way TestDeviceActivationPlugIn does, and
# calls Initialize(): every discovery surface fails to bind on a machine with
# no multicast route, and every one of those failures is a documented
# non-fatal path that nothing had ever run.
# Same source list as TestDeviceActivationPlugIn below, and for the same
# reason: the device is not in a library of its own, so a suite that
# constructs one compiles what it needs. Skipped where libASPL is, like that
# one.
if(ASPL_FOUND)
    add_executable(TestAES67DeviceOffline
        TestAES67DeviceOffline.cpp
        support/FakeRegistry.cpp
        ../Driver/AES67Device.cpp
        ../Driver/AES67IOHandler.cpp
        ../Driver/AudioThreadPriority.cpp
        ../Driver/DeviceActivation.cpp
        ../NetworkEngine/RTP/PCMCodec.cpp
        ../NetworkEngine/PTP/PTPClock.cpp
        ../NetworkEngine/PTP/PTPDInterface.cpp
        ../NetworkEngine/PTP/PTPArbitrator.cpp
        ../NetworkEngine/PTP/CoreAudioClockSource.cpp
        ../NetworkEngine/PTP/AudioClockDeviceList.cpp
        ${ASPL_SOURCES}
    )
    target_include_directories(TestAES67DeviceOffline PRIVATE ${PROJECT_SOURCE_DIR})
    target_include_directories(TestAES67DeviceOffline SYSTEM PRIVATE ${ASPL_INCLUDE_DIR})
    target_link_libraries(TestAES67DeviceOffline PRIVATE aes67_net doctest_headers
        "-framework CoreAudio" "-framework CoreFoundation" "-framework AudioToolbox" "-framework Accelerate")
    target_compile_features(TestAES67DeviceOffline PRIVATE cxx_std_17)
    if(ASPL_LIBRARY)
        target_link_libraries(TestAES67DeviceOffline PRIVATE ${ASPL_LIBRARY})
    endif()
endif()

# Test: PTP Arbitrator — offline, like TestPTPMaster: mostly constructed and
# asked, because start() binds 319/320 and spawns a monitor thread; what the
# suite does call start() for is the unprivileged refusal path.
add_executable(TestPTPArbitrator
    TestPTPArbitrator.cpp
    ../NetworkEngine/PTP/PTPArbitrator.cpp
    ../NetworkEngine/PTP/PTPMaster.cpp
    ../NetworkEngine/PTP/CoreAudioClockSource.cpp
    ../NetworkEngine/PTP/AudioClockDeviceList.cpp
    ../Driver/AudioThreadPriority.cpp
)
target_include_directories(TestPTPArbitrator PRIVATE ${PROJECT_SOURCE_DIR})
# CoreAudio, because CoreAudioClockSource is compiled in: the arbitrator's
# constructor chooses between it and the internal clock, and choosing is the
# branch this suite covers. No device is opened -- that needs one to exist.
target_link_libraries(TestPTPArbitrator PRIVATE aes67_net doctest_headers
    "-framework CoreAudio" "-framework CoreFoundation")
target_compile_features(TestPTPArbitrator PRIVATE cxx_std_17)

add_executable(TestPTPArbitratorRole
    TestPTPArbitratorRole.cpp
    ../NetworkEngine/PTP/PTPArbitrator.cpp
    ../NetworkEngine/PTP/PTPMaster.cpp
    ../NetworkEngine/PTP/CoreAudioClockSource.cpp
    ../NetworkEngine/PTP/AudioClockDeviceList.cpp
    ../Driver/AudioThreadPriority.cpp
)
target_include_directories(TestPTPArbitratorRole PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestPTPArbitratorRole PRIVATE aes67_net doctest_headers
    "-framework CoreAudio" "-framework CoreFoundation")
target_compile_features(TestPTPArbitratorRole PRIVATE cxx_std_17)

# Test: the local clock reference, and the list of what could be one.
# AudioClockDeviceList and CoreAudioClockSource were compiled into five suites
# and exercised by none, at 0% of 191 lines. CoreAudio directly, and no
# device is started: see the suite's own header for why not.
add_executable(TestAudioClockDevices
    TestAudioClockDevices.cpp
    ../NetworkEngine/PTP/CoreAudioClockSource.cpp
    ../NetworkEngine/PTP/AudioClockDeviceList.cpp
)
target_include_directories(TestAudioClockDevices PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestAudioClockDevices PRIVATE aes67_net doctest_headers
    "-framework CoreAudio" "-framework CoreFoundation")
target_compile_features(TestAudioClockDevices PRIVATE cxx_std_17)

# Test: the _nmos-node._tcp record set, which is how a controller finds this
# driver without a registry. The records are aes67-ravenna's, so this links
# the library that builds them.
add_executable(TestNodeAdvertiser
    TestNodeAdvertiser.cpp
    ../NetworkEngine/Discovery/NodeAdvertiser.cpp
)
target_include_directories(TestNodeAdvertiser PRIVATE ${PROJECT_SOURCE_DIR})
# aes67_ravenna alone: it links aes67_net itself, and naming both put the
# archive on the command line twice.
target_link_libraries(TestNodeAdvertiser PRIVATE aes67_ravenna doctest_headers)
target_compile_features(TestNodeAdvertiser PRIVATE cxx_std_17)

# Test: PTP Master / BMCA — offline only, see TestPTPMaster.cpp's own header
# comment for why it doesn't touch sockets. PTPMaster.cpp is compiled in: the
# suite was named for it and tested only what it is built on, which is why its
# 414 lines read as untested.
add_executable(TestPTPMaster
    TestPTPMaster.cpp
    ../NetworkEngine/PTP/PTPMaster.cpp
    ../Driver/AudioThreadPriority.cpp   # the transmit and receive threads ask for it
)

target_include_directories(TestPTPMaster PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestPTPMaster PRIVATE aes67_net)

target_link_libraries(TestPTPMaster PRIVATE doctest_headers)
target_compile_features(TestPTPMaster PRIVATE cxx_std_17)

# Test: RTSP DESCRIBE endpoint — real loopback TCP, ephemeral port
# (2026-08-31).
add_executable(TestRTSPServer
    TestRTSPServer.cpp
)

target_include_directories(TestRTSPServer PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestRTSPServer PRIVATE aes67_net)

target_link_libraries(TestRTSPServer PRIVATE doctest_headers)
target_compile_features(TestRTSPServer PRIVATE cxx_std_17)

# Test: SAP announcement parsing, against datagrams built byte by byte.
add_executable(TestSAPListener
    TestSAPListener.cpp
)

target_include_directories(TestSAPListener PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestSAPListener PRIVATE aes67_net)

target_link_libraries(TestSAPListener PRIVATE doctest_headers)
target_compile_features(TestSAPListener PRIVATE cxx_std_17)

# Test: which announcements are news, and what the list of them holds.
add_executable(TestSAPSessionList TestSAPSessionList.cpp)
target_include_directories(TestSAPSessionList PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestSAPSessionList PRIVATE aes67_net doctest_headers)
target_compile_features(TestSAPSessionList PRIVATE cxx_std_17)

# Test: the same listener on its socket, over the loopback.
add_executable(TestSAPListenerSocket TestSAPListenerSocket.cpp)
target_include_directories(TestSAPListenerSocket PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestSAPListenerSocket PRIVATE aes67_net doctest_headers)
target_compile_features(TestSAPListenerSocket PRIVATE cxx_std_17)

# Test: what the RTCP monitor records from a packet, without a socket.
add_executable(TestRTCPMonitor
    TestRTCPMonitor.cpp
)

target_include_directories(TestRTCPMonitor PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestRTCPMonitor PRIVATE aes67_net)

target_link_libraries(TestRTCPMonitor PRIVATE doctest_headers)
target_compile_features(TestRTCPMonitor PRIVATE cxx_std_17)

# Test: the HTTP client, against a server made of a loopback socket.

# Test: the RTSP client's messages -- a request written, a response read --
# without a socket.
add_executable(TestRTSPCodec
    TestRTSPCodec.cpp
)

target_include_directories(TestRTSPCodec PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestRTSPCodec PRIVATE aes67_net)

target_link_libraries(TestRTSPCodec PRIVATE doctest_headers)
target_compile_features(TestRTSPCodec PRIVATE cxx_std_17)

# Test: RTSP URL parsing, without a server.
add_executable(TestRTSPClient
    TestRTSPClient.cpp
)

target_include_directories(TestRTSPClient PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestRTSPClient PRIVATE aes67_net)

target_link_libraries(TestRTSPClient PRIVATE doctest_headers)
target_compile_features(TestRTSPClient PRIVATE cxx_std_17)

# Test: SAP announcements built here, read back by the listener's parser.
add_executable(TestSAPAnnouncer
    TestSAPAnnouncer.cpp
)

target_include_directories(TestSAPAnnouncer PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestSAPAnnouncer PRIVATE aes67_net)

target_link_libraries(TestSAPAnnouncer PRIVATE doctest_headers)
target_compile_features(TestSAPAnnouncer PRIVATE cxx_std_17)

# Test: the socket-layer helpers this repository supplies to the core.
add_executable(TestNetworkUtils
    TestNetworkUtils.cpp
)

target_include_directories(TestNetworkUtils PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestNetworkUtils PRIVATE aes67_net)

target_link_libraries(TestNetworkUtils PRIVATE doctest_headers)
target_compile_features(TestNetworkUtils PRIVATE cxx_std_17)

# Test: passive PTP peer discovery, from messages handed in directly.
add_executable(TestPTPPeerObserver
    TestPTPPeerObserver.cpp
)

target_include_directories(TestPTPPeerObserver PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestPTPPeerObserver PRIVATE aes67_net)

target_link_libraries(TestPTPPeerObserver PRIVATE doctest_headers)
target_compile_features(TestPTPPeerObserver PRIVATE cxx_std_17)

# Test: interface selection, against whatever interfaces this machine has.
add_executable(TestNetworkInterfaceDetection
    TestNetworkInterfaceDetection.cpp
)

target_include_directories(TestNetworkInterfaceDetection PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestNetworkInterfaceDetection PRIVATE aes67_net)

target_link_libraries(TestNetworkInterfaceDetection PRIVATE doctest_headers)
target_compile_features(TestNetworkInterfaceDetection PRIVATE cxx_std_17)

# Test: teardown plumbing — the cleanup manager and the RAII guards.
add_executable(TestResourceCleanup
    TestResourceCleanup.cpp
)

target_include_directories(TestResourceCleanup PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestResourceCleanup PRIVATE aes67_net)

target_link_libraries(TestResourceCleanup PRIVATE doctest_headers)
target_compile_features(TestResourceCleanup PRIVATE cxx_std_17)

# Test: multicast memberships kept alive, against loopback sockets.
add_executable(TestMulticastRejoiner
    TestMulticastRejoiner.cpp
)

target_include_directories(TestMulticastRejoiner PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestMulticastRejoiner PRIVATE aes67_net)

target_link_libraries(TestMulticastRejoiner PRIVATE doctest_headers)
target_compile_features(TestMulticastRejoiner PRIVATE cxx_std_17)

# Test: the IS-05 Connection API, routed directly and over a socket.
add_executable(TestConnectionAPI
    TestConnectionAPI.cpp
)

target_include_directories(TestConnectionAPI PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestConnectionAPI PRIVATE aes67_net)

target_link_libraries(TestConnectionAPI PRIVATE doctest_headers)
target_compile_features(TestConnectionAPI PRIVATE cxx_std_17)

add_executable(TestNodeAPI
    TestNodeAPI.cpp
)
target_include_directories(TestNodeAPI PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestNodeAPI PRIVATE aes67_net)
target_link_libraries(TestNodeAPI PRIVATE doctest_headers)
target_compile_features(TestNodeAPI PRIVATE cxx_std_17)

# Test: registering as an IS-04 node, against a registry made of a socket.
add_executable(TestNMOSRegistration
    TestNMOSRegistration.cpp
    support/FakeRegistry.cpp
)

# Test: how often the driver heartbeats, and where it goes when a registry
# stops answering. Its own target because it spends real seconds.
add_executable(TestNMOSHeartbeat
    TestNMOSHeartbeat.cpp
    support/FakeRegistry.cpp
)

target_include_directories(TestNMOSHeartbeat PRIVATE
    ${PROJECT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(TestNMOSHeartbeat PRIVATE aes67_net)
target_link_libraries(TestNMOSHeartbeat PRIVATE doctest_headers)
target_compile_features(TestNMOSHeartbeat PRIVATE cxx_std_17)

target_include_directories(TestNMOSRegistration PRIVATE
    ${PROJECT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(TestNMOSRegistration PRIVATE aes67_net)

target_link_libraries(TestNMOSRegistration PRIVATE doctest_headers)
target_compile_features(TestNMOSRegistration PRIVATE cxx_std_17)

# Test: this slave against the bytes the AES67-MasterBox puts on the wire,
# replayed through PTPSlave::deliverMessage. No sockets: see the file's head.
add_executable(TestPTPMasterBoxInterop
    TestPTPMasterBoxInterop.cpp
)

target_include_directories(TestPTPMasterBoxInterop PRIVATE
    ${PROJECT_SOURCE_DIR}
)

# The last case compares this file's hand-written messages against the ones
# t41-ptp emits when it runs, so the model cannot drift from the library.
target_compile_definitions(TestPTPMasterBoxInterop PRIVATE
    T41_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../../t41-ptp/test/fixtures/t41-master.txt"
)

target_link_libraries(TestPTPMasterBoxInterop PRIVATE aes67_net)

target_link_libraries(TestPTPMasterBoxInterop PRIVATE doctest_headers)
target_compile_features(TestPTPMasterBoxInterop PRIVATE cxx_std_17)

# Test: what a receive loop is told when it waits on its sockets.
add_executable(TestSelectWait
    TestSelectWait.cpp
)

target_include_directories(TestSelectWait PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestSelectWait PRIVATE doctest_headers)
target_compile_features(TestSelectWait PRIVATE cxx_std_17)

# Test: what a slave computes from any master's messages, handed to it the
# same way.
add_executable(TestPTPSlave
    TestPTPSlave.cpp
)

target_include_directories(TestPTPSlave PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestPTPSlave PRIVATE aes67_net)

target_link_libraries(TestPTPSlave PRIVATE doctest_headers)
target_compile_features(TestPTPSlave PRIVATE cxx_std_17)

# Test: the C face of that discovery, which is what the controller
# application links against -- it has no driver and no Core Audio.
add_executable(TestDiscoveryBridge
    TestDiscoveryBridge.cpp
)

target_include_directories(TestDiscoveryBridge PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestDiscoveryBridge PRIVATE aes67_net)
target_link_libraries(TestDiscoveryBridge PRIVATE doctest_headers)
target_compile_features(TestDiscoveryBridge PRIVATE cxx_std_17)

# Test: the step from a registered _rtsp._tcp service to a session in the
# directory, driven with a fetcher the test supplies rather than a device.
add_executable(TestRTSPSessionDiscovery
    TestRTSPSessionDiscovery.cpp
)

target_include_directories(TestRTSPSessionDiscovery PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestRTSPSessionDiscovery PRIVATE aes67_net)
target_link_libraries(TestRTSPSessionDiscovery PRIVATE doctest_headers)
target_compile_features(TestRTSPSessionDiscovery PRIVATE cxx_std_17)

# Test: the one list every discoverer arrives at -- SAP, RTSP and NMOS
# sightings of the same session merged by the session's own identity.
add_executable(TestSessionDirectory
    TestSessionDirectory.cpp
    ../NetworkEngine/Discovery/SessionDirectory.cpp
)

target_include_directories(TestSessionDirectory PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestSessionDirectory PRIVATE aes67_core doctest_headers)
target_compile_features(TestSessionDirectory PRIVATE cxx_std_17)

# The impairment policy suite went with the relay to
# Eines/packages/aoip-stress-lab on 2026-09-16 (tests/test_aoip_impair.cpp).

# Test: this slave against the bytes t41-ptp emits when it runs, replayed
# from a fixture its own host build generates (make -C test fixture there).
# The sibling suite TestPTPMasterBoxInterop covers the same ground with bytes
# written by hand from reading that library's source; this one cannot go
# stale the same way.
add_executable(TestPTPT41Interop
    TestPTPT41Interop.cpp
)

target_include_directories(TestPTPT41Interop PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_compile_definitions(TestPTPT41Interop PRIVATE
    T41_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../../t41-ptp/test/fixtures/t41-master.txt"
)

target_link_libraries(TestPTPT41Interop PRIVATE aes67_net)
target_link_libraries(TestPTPT41Interop PRIVATE doctest_headers)
target_compile_features(TestPTPT41Interop PRIVATE cxx_std_17)

# Test: this driver's SAP against the AES67 Linux daemon's rules for taking
# it. The daemon is bondagit/aes67-linux-daemon, built from its own checkout
# and no longer carried in this tree; support/DaemonSap mirrors its receive
# path from source and names the file it came from, since there is nothing
# here to diff against.
add_executable(TestDaemonSAPInterop
    TestDaemonSAPInterop.cpp
    support/DaemonSap.cpp
)

target_include_directories(TestDaemonSAPInterop PRIVATE
    ${PROJECT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(TestDaemonSAPInterop PRIVATE aes67_net)

target_link_libraries(TestDaemonSAPInterop PRIVATE doctest_headers)
target_compile_features(TestDaemonSAPInterop PRIVATE cxx_std_17)

# Test: this driver's RTSP DESCRIBE (both the server that answers one and
# the client that sends one) against the AES67 Linux daemon's rules for it.
# support/DaemonRtsp mirrors the daemon's rtsp_client.cpp and
# rtsp_server.cpp, read from source, the same way support/DaemonSap mirrors
# its SAP.
add_executable(TestDaemonRTSPInterop
    TestDaemonRTSPInterop.cpp
    support/DaemonRtsp.cpp
)

target_include_directories(TestDaemonRTSPInterop PRIVATE
    ${PROJECT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(TestDaemonRTSPInterop PRIVATE aes67_net)

target_link_libraries(TestDaemonRTSPInterop PRIVATE doctest_headers)
target_compile_features(TestDaemonRTSPInterop PRIVATE cxx_std_17)

# Test: the DSCP marking, read back off a real socket.
add_executable(TestNetworkQoS
    TestNetworkQoS.cpp
)

target_include_directories(TestNetworkQoS PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestNetworkQoS PRIVATE aes67_net)

# Test: millisToAbsolute()'s conversion, including the out-of-range case an
# unclamped PTPMasterConfig interval can reach. AudioThreadPriority.cpp is
# in DRIVER_SOURCES (Mach thread policy, not portable), so it is compiled
# in directly rather than pulled from aes67_net, the same way TestPCMCodec
# compiles PCMCodec.cpp below.
add_executable(TestAudioThreadPriority
    TestAudioThreadPriority.cpp
    ../Driver/AudioThreadPriority.cpp
)

target_include_directories(TestAudioThreadPriority PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestAudioThreadPriority PRIVATE doctest_headers)
target_compile_features(TestAudioThreadPriority PRIVATE cxx_std_17)

target_link_libraries(TestNetworkQoS PRIVATE doctest_headers)
target_compile_features(TestNetworkQoS PRIVATE cxx_std_17)

# Test: fetching a session description from a file, an HTTP server or an
# RTSP DESCRIBE, over real loopback sockets.
add_executable(TestSDPFetcher
    TestSDPFetcher.cpp
)

target_include_directories(TestSDPFetcher PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestSDPFetcher PRIVATE aes67_net)

target_link_libraries(TestSDPFetcher PRIVATE doctest_headers)
target_compile_features(TestSDPFetcher PRIVATE cxx_std_17)

# Test: mDNS browser — talks to the real system responder; skips itself
# where mDNS is unreachable (2026-08-31).
add_executable(TestMDNSBrowser
    TestMDNSBrowser.cpp
)

target_include_directories(TestMDNSBrowser PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestMDNSBrowser PRIVATE aes67_net)

target_link_libraries(TestMDNSBrowser PRIVATE doctest_headers)
target_compile_features(TestMDNSBrowser PRIVATE cxx_std_17)

# Test: PTP loopback — real master and slave over lo0 multicast on
# unprivileged high ports; the only test that runs the full §11.3
# delay exchange end to end (2026-08-31).
add_executable(TestPTPLoopback
    TestPTPLoopback.cpp
    ../Driver/AudioThreadPriority.cpp
)

target_include_directories(TestPTPLoopback PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestPTPLoopback PRIVATE aes67_net)

target_link_libraries(TestPTPLoopback PRIVATE doctest_headers)
target_compile_features(TestPTPLoopback PRIVATE cxx_std_17)

# Test: what a running slave and master do as time goes by, against messages
# this suite writes itself. Sockets on lo0, threads and the wall clock, so it
# is a `timing` suite; the delay arithmetic, which needs none of them, is in
# TestPTPSlave.
add_executable(TestPTPDelayExchange
    TestPTPDelayExchange.cpp
    ../Driver/AudioThreadPriority.cpp
)

target_include_directories(TestPTPDelayExchange PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestPTPDelayExchange PRIVATE aes67_net)

target_link_libraries(TestPTPDelayExchange PRIVATE doctest_headers)
target_compile_features(TestPTPDelayExchange PRIVATE cxx_std_17)

add_executable(TestPTPService TestPTPService.cpp)
target_include_directories(TestPTPService PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestPTPService PRIVATE aes67_net doctest_headers)
target_compile_features(TestPTPService PRIVATE cxx_std_17)

# Whether the protocol's version came with a later one of the driver.
add_executable(TestPTPServiceVersion TestPTPServiceVersion.cpp)
target_link_libraries(TestPTPServiceVersion PRIVATE aes67_net doctest_headers)
target_compile_definitions(TestPTPServiceVersion PRIVATE
    AES67_DRIVER_VERSION="${VERSION_STRING}")
target_compile_features(TestPTPServiceVersion PRIVATE cxx_std_17)

add_executable(TestPTPDInterface
    TestPTPDInterface.cpp
    ../NetworkEngine/PTP/PTPDInterface.cpp
    ../NetworkEngine/PTP/PTPArbitrator.cpp
    ../NetworkEngine/PTP/CoreAudioClockSource.cpp
    ../NetworkEngine/PTP/AudioClockDeviceList.cpp
    ../Driver/AudioThreadPriority.cpp
)

target_include_directories(TestPTPDInterface PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestPTPDInterface PRIVATE aes67_net)
target_link_libraries(TestPTPDInterface PRIVATE
    "-framework CoreAudio"
    "-framework CoreFoundation"
    "-framework AudioToolbox"
)

target_link_libraries(TestPTPDInterface PRIVATE doctest_headers)
target_compile_features(TestPTPDInterface PRIVATE cxx_std_17)

# The suites that make a StreamManager, with what the engine pulls in.
foreach(suite StreamManager SinkRepoint SinkRepointNetwork SenderRepoint MultiStream WaitingStreams SavedStreams)
    add_executable(Test${suite}
        Test${suite}.cpp
        ../NetworkEngine/PTP/PTPClock.cpp
        ../NetworkEngine/PTP/PTPDInterface.cpp
        ../NetworkEngine/PTP/PTPSlave.cpp
        ../NetworkEngine/PTP/PTPSlaveSockets.cpp
        ../NetworkEngine/PTP/PTPMaster.cpp
        ../NetworkEngine/PTP/PTPArbitrator.cpp
        ../NetworkEngine/PTP/CoreAudioClockSource.cpp
        ../NetworkEngine/PTP/AudioClockDeviceList.cpp
        ../NetworkEngine/NetworkInterfaceDetection.cpp
        ../NetworkEngine/RTP/PCMCodec.cpp
        ../Driver/AudioThreadPriority.cpp
    )
    target_include_directories(Test${suite} PRIVATE ${PROJECT_SOURCE_DIR})
    target_link_libraries(Test${suite} PRIVATE aes67_net doctest_headers
        "-framework CoreAudio"
        "-framework CoreFoundation"
        # PCMCodec converts samples with vDSP.
        "-framework Accelerate"
    )
    target_compile_features(Test${suite} PRIVATE cxx_std_17)
endforeach()

# What it takes from a class each: which clocks run for the streams, and the
# thread that looks whether one has locked.
foreach(suite StreamClocks RepeatingTask)
    add_executable(Test${suite} Test${suite}.cpp)
    target_include_directories(Test${suite} PRIVATE ${PROJECT_SOURCE_DIR})
    target_link_libraries(Test${suite} PRIVATE aes67_net doctest_headers)
    target_compile_features(Test${suite} PRIVATE cxx_std_17)
endforeach()

# Test: the two real-time callbacks, driven directly. Needs libASPL for the
# handler's base class, like the benchmark below, and compiles the handler
# itself rather than linking a library that does not carry it.
if(ASPL_FOUND)
    add_executable(TestIOHandler
        TestIOHandler.cpp
        ../Driver/AES67IOHandler.cpp
        ${ASPL_SOURCES}
    )
    target_include_directories(TestIOHandler PRIVATE ${PROJECT_SOURCE_DIR})
    target_include_directories(TestIOHandler SYSTEM PRIVATE ${ASPL_INCLUDE_DIR})
    target_link_libraries(TestIOHandler PRIVATE aes67_net doctest_headers)
    target_compile_features(TestIOHandler PRIVATE cxx_std_17)
    if(ASPL_LIBRARY)
        target_link_libraries(TestIOHandler PRIVATE ${ASPL_LIBRARY})
    endif()
    target_link_libraries(TestIOHandler PRIVATE
        "-framework CoreAudio"
        "-framework CoreFoundation"
        "-framework AudioToolbox"
    )
endif()

# Benchmark: I/O Handler Performance (requires libASPL)
if(ASPL_FOUND)
    add_executable(BenchmarkIOHandler
        BenchmarkIOHandler.cpp
        ../Driver/AES67IOHandler.cpp
        ${ASPL_SOURCES}
    )

    target_include_directories(BenchmarkIOHandler PRIVATE
        ${PROJECT_SOURCE_DIR}
    )
    # Same as the driver bundle: vendored headers as SYSTEM, vendored sources
    # compiled with warnings off, so what is left is ours.
    target_include_directories(BenchmarkIOHandler SYSTEM PRIVATE ${ASPL_INCLUDE_DIR})
    set_source_files_properties(${ASPL_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")

    target_link_libraries(BenchmarkIOHandler PRIVATE aes67_net)

    target_link_libraries(BenchmarkIOHandler PRIVATE doctest_headers)
target_compile_features(BenchmarkIOHandler PRIVATE cxx_std_17)

    # Link libASPL for benchmark (system install case; the submodule case
    # compiles ASPL_SOURCES directly into the target above instead)
    if(ASPL_LIBRARY)
        target_link_libraries(BenchmarkIOHandler PRIVATE ${ASPL_LIBRARY})
    endif()

    # aspl::Convert and aspl::Driver call into CoreFoundation/CoreAudio
    # directly (CFURL, CFUUID...); the AES67Driver target links these, this
    # one didn't.
    target_link_libraries(BenchmarkIOHandler PRIVATE
        "-framework CoreAudio"
        "-framework CoreFoundation"
        "-framework AudioToolbox"
    )
endif()

# Integration Test: the activation flag decides whether a device is published.
# Needs libASPL, like the benchmark above, so it is skipped where that is.
if(ASPL_FOUND)
    add_executable(TestDeviceActivationPlugIn
        TestDeviceActivationPlugIn.cpp
        ../Driver/AES67Device.cpp
        ../Driver/AES67IOHandler.cpp
        ../Driver/AudioThreadPriority.cpp
        ../Driver/DeviceActivation.cpp
        ../NetworkEngine/RTP/PCMCodec.cpp
        ../NetworkEngine/PTP/PTPClock.cpp
        ../NetworkEngine/PTP/PTPDInterface.cpp
        ../NetworkEngine/PTP/PTPArbitrator.cpp
        ../NetworkEngine/PTP/CoreAudioClockSource.cpp
        ../NetworkEngine/PTP/AudioClockDeviceList.cpp
        ${ASPL_SOURCES}
    )

    target_include_directories(TestDeviceActivationPlugIn PRIVATE
        ${PROJECT_SOURCE_DIR}
    )
    target_include_directories(TestDeviceActivationPlugIn SYSTEM PRIVATE ${ASPL_INCLUDE_DIR})

    target_link_libraries(TestDeviceActivationPlugIn PRIVATE aes67_net)
    target_link_libraries(TestDeviceActivationPlugIn PRIVATE doctest_headers)
    target_compile_features(TestDeviceActivationPlugIn PRIVATE cxx_std_17)

    if(ASPL_LIBRARY)
        target_link_libraries(TestDeviceActivationPlugIn PRIVATE ${ASPL_LIBRARY})
    endif()

    target_link_libraries(TestDeviceActivationPlugIn PRIVATE
        "-framework CoreAudio"
        "-framework CoreFoundation"
        "-framework AudioToolbox"
        # PCMCodec converts samples with vDSP.
        "-framework Accelerate"
    )
endif()

# Integration Test: Full Audio Path
add_executable(TestIntegrationAudioPath
    TestIntegrationAudioPath.cpp
    ../NetworkEngine/RTP/RTPReceiver.cpp
    ../NetworkEngine/RTP/RTPTransmitter.cpp
    ../NetworkEngine/RTP/PCMCodec.cpp
    ../NetworkEngine/RTP/SimpleRTP.cpp
    ../Driver/AudioThreadPriority.cpp
    ../NetworkEngine/NetworkInterfaceDetection.cpp
)

target_include_directories(TestIntegrationAudioPath PRIVATE
    ${PROJECT_SOURCE_DIR}
)

target_link_libraries(TestIntegrationAudioPath PRIVATE aes67_net)

target_link_libraries(TestIntegrationAudioPath PRIVATE doctest_headers)
target_compile_features(TestIntegrationAudioPath PRIVATE cxx_std_17)

target_link_libraries(TestIntegrationAudioPath PRIVATE "-framework Accelerate")

# Integration Test: sender restarts, second senders, source filters, losses,
# packet times and the media clock, over loopback sockets.
add_executable(TestStreamConformance
    TestStreamConformance.cpp
    ../NetworkEngine/RTP/RTPReceiver.cpp
    ../NetworkEngine/RTP/RTPTransmitter.cpp
    ../NetworkEngine/RTP/PCMCodec.cpp
    ../NetworkEngine/RTP/SimpleRTP.cpp
    ../Driver/AudioThreadPriority.cpp
    ../NetworkEngine/NetworkInterfaceDetection.cpp
)
target_include_directories(TestStreamConformance PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestStreamConformance PRIVATE aes67_net doctest_headers
    "-framework Accelerate")
target_compile_features(TestStreamConformance PRIVATE cxx_std_17)

# Test: source filters against packet addresses. The header takes in_addr_t, so
# it is this package's and not the platform-free core's.
add_executable(TestSourceFilterSet TestSourceFilterSet.cpp)
target_include_directories(TestSourceFilterSet PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestSourceFilterSet PRIVATE aes67_net doctest_headers)
target_compile_features(TestSourceFilterSet PRIVATE cxx_std_17)

# Test: PCM Codec (float<->L16/L24, interleave) — pins the DSP behaviour
add_executable(TestPCMCodec
    TestPCMCodec.cpp
    ../NetworkEngine/RTP/PCMCodec.cpp
)
target_include_directories(TestPCMCodec PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestPCMCodec PRIVATE aes67_net)

target_link_libraries(TestPCMCodec PRIVATE doctest_headers)
target_compile_features(TestPCMCodec PRIVATE cxx_std_17)
target_link_libraries(TestPCMCodec PRIVATE "-framework Accelerate")

# Test: a packet's payload to the device rings, without a socket or a thread.
add_executable(TestPCMPlayout
    TestPCMPlayout.cpp
    ../NetworkEngine/RTP/PCMCodec.cpp
)
target_include_directories(TestPCMPlayout PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(TestPCMPlayout PRIVATE aes67_net doctest_headers "-framework Accelerate")
target_compile_features(TestPCMPlayout PRIVATE cxx_std_17)

# Add tests to CTest
enable_testing()
add_test(NAME RTPReceiver COMMAND TestRTPReceiver)
add_test(NAME RTPTransmitter COMMAND TestRTPTransmitter)
add_test(NAME StreamStart COMMAND TestStreamStart)
add_test(NAME PTPClock COMMAND TestPTPClock)
add_test(NAME PTPMaster COMMAND TestPTPMaster)
add_test(NAME PTPArbitrator COMMAND TestPTPArbitrator)
add_test(NAME PTPArbitratorRole COMMAND TestPTPArbitratorRole)
add_test(NAME AudioClockDevices COMMAND TestAudioClockDevices)
add_test(NAME NodeAdvertiser COMMAND TestNodeAdvertiser)
add_test(NAME AES67DeviceOffline COMMAND TestAES67DeviceOffline)
add_test(NAME PTPLoopback COMMAND TestPTPLoopback)
add_test(NAME PTPDelayExchange COMMAND TestPTPDelayExchange)
add_test(NAME PTPService COMMAND TestPTPService)
add_test(NAME PTPServiceVersion COMMAND TestPTPServiceVersion)
add_test(NAME PTPDInterface COMMAND TestPTPDInterface)
add_test(NAME MDNSBrowser COMMAND TestMDNSBrowser)
add_test(NAME RTSPServer COMMAND TestRTSPServer)
add_test(NAME SDPFetcher COMMAND TestSDPFetcher)
add_test(NAME NetworkQoS COMMAND TestNetworkQoS)
add_test(NAME AudioThreadPriority COMMAND TestAudioThreadPriority)
if(ASPL_FOUND)
    add_test(NAME IOHandler COMMAND TestIOHandler)
    set_tests_properties(IOHandler PROPERTIES LABELS "unit" TIMEOUT 60)
endif()
add_test(NAME DaemonSAPInterop COMMAND TestDaemonSAPInterop)
add_test(NAME DaemonRTSPInterop COMMAND TestDaemonRTSPInterop)
add_test(NAME PTPMasterBoxInterop COMMAND TestPTPMasterBoxInterop)
add_test(NAME PTPSlave COMMAND TestPTPSlave)
add_test(NAME SelectWait COMMAND TestSelectWait)
add_test(NAME PTPT41Interop COMMAND TestPTPT41Interop)
add_test(NAME SessionDirectory COMMAND TestSessionDirectory)
add_test(NAME RTSPSessionDiscovery COMMAND TestRTSPSessionDiscovery)
add_test(NAME DiscoveryBridge COMMAND TestDiscoveryBridge)
add_test(NAME NMOSRegistration COMMAND TestNMOSRegistration)
add_test(NAME NMOSHeartbeat COMMAND TestNMOSHeartbeat)
add_test(NAME ConnectionAPI COMMAND TestConnectionAPI)
add_test(NAME NodeAPI COMMAND TestNodeAPI)
add_test(NAME SAPListener COMMAND TestSAPListener)
add_test(NAME SAPSessionList COMMAND TestSAPSessionList)
add_test(NAME SAPListenerSocket COMMAND TestSAPListenerSocket)
add_test(NAME RTCPMonitor COMMAND TestRTCPMonitor)
add_test(NAME RTSPClient COMMAND TestRTSPClient)
add_test(NAME RTSPCodec COMMAND TestRTSPCodec)
add_test(NAME SAPAnnouncer COMMAND TestSAPAnnouncer)
add_test(NAME NetworkUtils COMMAND TestNetworkUtils)
add_test(NAME PTPPeerObserver COMMAND TestPTPPeerObserver)
add_test(NAME NetworkInterfaceDetection COMMAND TestNetworkInterfaceDetection)
add_test(NAME ResourceCleanup COMMAND TestResourceCleanup)
add_test(NAME MulticastRejoiner COMMAND TestMulticastRejoiner)
add_test(NAME StreamManager COMMAND TestStreamManager)
add_test(NAME SinkRepoint COMMAND TestSinkRepoint)
add_test(NAME SinkRepointNetwork COMMAND TestSinkRepointNetwork)
add_test(NAME SenderRepoint COMMAND TestSenderRepoint)
add_test(NAME WaitingStreams COMMAND TestWaitingStreams)
add_test(NAME SavedStreams COMMAND TestSavedStreams)
add_test(NAME StreamClocks COMMAND TestStreamClocks)
add_test(NAME RepeatingTask COMMAND TestRepeatingTask)
add_test(NAME PCMCodec COMMAND TestPCMCodec)
add_test(NAME PCMPlayout COMMAND TestPCMPlayout)
add_test(NAME MultiStream COMMAND TestMultiStream)
add_test(NAME IntegrationAudioPath COMMAND TestIntegrationAudioPath)
add_test(NAME StreamConformance COMMAND TestStreamConformance)
add_test(NAME SourceFilterSet COMMAND TestSourceFilterSet)
add_test(NAME DeviceActivation COMMAND TestDeviceActivation)
if(TARGET TestDeviceActivationPlugIn)
    add_test(NAME DeviceActivationPlugIn COMMAND TestDeviceActivationPlugIn)
    set_tests_properties(DeviceActivationPlugIn PROPERTIES LABELS "integration" TIMEOUT 60)
endif()

# Labels drive what the local gate runs. scripts/gate.sh excludes the
# `timing` label rather than naming suites in a regex, so a new test that
# depends on wall-clock behaviour is excluded the
# moment it is labelled, without anyone remembering to edit the gate.
#
# `network` is separate from `timing` on purpose: the sanitizer runs want the
# concurrent and wall-clock suites -- that is where a race would show -- but
# still cannot run anything that needs real multicast sockets on a developer
# machine.
#
# Every test also gets a TIMEOUT. The gate runs from a pre-push hook, so a
# hung test blocks the push forever with no output; the slowest suite today
# is IntegrationAudioPath at ~2.2s, so 60s is generous by more than an order
# of magnitude and still bounded.
set_tests_properties(RTPReceiver PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(RTPTransmitter PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(StreamStart PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(PTPClock PROPERTIES LABELS "unit;timing" TIMEOUT 60)
# The cadence case in this suite sleeps five seconds by the wall clock and
# sends to the PTP group, so the suite carries both labels now: the gate skips
# `timing`, the sanitizer runs skip `network`, and a full local ctest runs it.
set_tests_properties(PTPMaster PROPERTIES LABELS "unit;timing;network" TIMEOUT 90)
set_tests_properties(PTPArbitrator PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(PTPArbitratorRole PROPERTIES LABELS "unit;timing" TIMEOUT 60)
set_tests_properties(AudioClockDevices PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(NodeAdvertiser PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(AES67DeviceOffline PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(DeviceActivation PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(StreamManager PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(SinkRepoint PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(SinkRepointNetwork PROPERTIES LABELS "unit;network" TIMEOUT 60)
set_tests_properties(SenderRepoint PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(WaitingStreams PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(SavedStreams PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(StreamClocks PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(RepeatingTask PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(PCMCodec PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(SDPFetcher PROPERTIES LABELS "unit;network" TIMEOUT 60)
set_tests_properties(NetworkQoS PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(AudioThreadPriority PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(PTPMasterBoxInterop PROPERTIES LABELS "unit;interop" TIMEOUT 60)
set_tests_properties(PTPSlave PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(SelectWait PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(NMOSRegistration PROPERTIES LABELS "unit;network" TIMEOUT 60)
set_tests_properties(NMOSHeartbeat PROPERTIES LABELS "unit;timing;network" TIMEOUT 60)
set_tests_properties(ConnectionAPI PROPERTIES LABELS "unit;network" TIMEOUT 60)
set_tests_properties(NodeAPI PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(SAPListener PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(SAPSessionList PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(SAPListenerSocket PROPERTIES LABELS "network" TIMEOUT 60)
set_tests_properties(RTCPMonitor PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(RTSPClient PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(RTSPCodec PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(SAPAnnouncer PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(NetworkUtils PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(PTPPeerObserver PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(NetworkInterfaceDetection PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(ResourceCleanup PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(MulticastRejoiner PROPERTIES LABELS "unit;network" TIMEOUT 60)
set_tests_properties(PCMPlayout PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(MultiStream PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(IntegrationAudioPath PROPERTIES LABELS "integration;timing;network" TIMEOUT 60)
# Its sockets are all on 127.0.0.1, so the sanitizer runs take it.
set_tests_properties(StreamConformance PROPERTIES LABELS "integration;timing" TIMEOUT 60)
set_tests_properties(SourceFilterSet PROPERTIES LABELS "unit" TIMEOUT 60)
set_tests_properties(PTPLoopback PROPERTIES LABELS "integration;timing;network" TIMEOUT 90)
set_tests_properties(PTPDelayExchange PROPERTIES LABELS "unit;timing;network" TIMEOUT 60)
# Wall-clock waits (staleness has to actually elapse), no network.
set_tests_properties(PTPService PROPERTIES LABELS "integration;timing" TIMEOUT 60)
set_tests_properties(PTPServiceVersion PROPERTIES LABELS "unit" TIMEOUT 60)
# The seconds that a daemon and a slave are given, one after the other. Its
# multicast stays on lo0, so the sanitizer runs take it.
set_tests_properties(PTPDInterface PROPERTIES LABELS "integration;timing" TIMEOUT 240)
set_tests_properties(MDNSBrowser PROPERTIES LABELS "integration;network" TIMEOUT 60)
set_tests_properties(RTSPServer PROPERTIES LABELS "integration;network" TIMEOUT 60)
set_tests_properties(DaemonRTSPInterop PROPERTIES LABELS "integration;network;interop" TIMEOUT 60)

message(STATUS "Tests configured:")
message(STATUS "  - TestSDPParser")
message(STATUS "  - TestChannelMapper")
message(STATUS "  - TestRTPReceiver")
message(STATUS "  - TestRTPTransmitter")
message(STATUS "  - TestStreamStart")
message(STATUS "  - TestPTPClock")
message(STATUS "  - TestPTPMaster")
message(STATUS "  - TestCompatibilityProfile")
message(STATUS "  - TestStreamManager")
message(STATUS "  - TestStreamConfig (NEW)")
message(STATUS "  - TestMultiStream (Integration)")
message(STATUS "  - TestIntegrationAudioPath (Integration)")
message(STATUS "")
message(STATUS "Benchmarks configured:")
message(STATUS "  - BenchmarkIOHandler")
message(STATUS "")
message(STATUS "Run tests with: ctest or make test")
message(STATUS "Run benchmarks manually: ./BenchmarkIOHandler")
