# Copyright © 2026 Jaume Puig. All rights reserved. See LICENSE.
#
# The suites that run on Linux: the same test files the macOS build runs,
# against aes67_net_portable. One test file and two systems, so a behaviour
# that differs between them fails on one of the two instead of being two
# opinions in two files.

if(NOT DEFINED AES67_DOCTEST_DIR)
    set(AES67_DOCTEST_DIR "${PROJECT_SOURCE_DIR}/../../external/doctest/doctest")
endif()
if(NOT TARGET doctest_headers)
    add_library(doctest_headers INTERFACE)
    target_include_directories(doctest_headers INTERFACE ${AES67_DOCTEST_DIR})
endif()

find_package(Threads REQUIRED)

function(add_portable_test name)
    list(TRANSFORM ARGN PREPEND "${PROJECT_SOURCE_DIR}/Tests/")
    add_executable(${name} ${PROJECT_SOURCE_DIR}/Tests/${name}.cpp ${ARGN})
    target_include_directories(${name} PRIVATE
        ${PROJECT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/Tests
        ${PROJECT_SOURCE_DIR}/../aes67-core/Tests
    )
    target_link_libraries(${name} PRIVATE aes67_net_portable doctest_headers Threads::Threads)
    add_test(NAME Portable.${name} COMMAND ${name})
    set_tests_properties(Portable.${name} PROPERTIES TIMEOUT 60)
endfunction()

add_portable_test(TestRTPReceiver)
add_portable_test(TestRTPTransmitter)
add_portable_test(TestIntegrationAudioPath)
add_portable_test(TestPCMCodec)
add_portable_test(TestPCMPlayout)
add_portable_test(TestNetworkUtils)
add_portable_test(TestNetworkInterfaceDetection)
add_portable_test(TestMulticastRejoiner)
add_portable_test(TestNetworkQoS)
add_portable_test(TestRTCPMonitor)
add_portable_test(TestSAPListener)
add_portable_test(TestSAPSessionList)
add_portable_test(TestSAPListenerSocket)
add_portable_test(TestSessionDirectory)
add_portable_test(TestSAPAnnouncer)
add_portable_test(TestRTSPServer)
add_portable_test(TestRTSPClient)
add_portable_test(TestRTSPCodec)
add_portable_test(TestSDPFetcher)
add_portable_test(TestPTPMaster)
add_portable_test(TestSelectWait)
add_portable_test(TestPTPSlave)
add_portable_test(TestPTPLoopback)
add_portable_test(TestPTPPeerObserver)
# The oracles: what other implementations send and accept.
add_portable_test(TestDaemonSAPInterop support/DaemonSap.cpp)
add_portable_test(TestDaemonRTSPInterop support/DaemonRtsp.cpp)
add_portable_test(TestPTPMasterBoxInterop)
add_portable_test(TestPTPT41Interop)
foreach(name TestPTPMasterBoxInterop TestPTPT41Interop)
    target_compile_definitions(${name} PRIVATE
        T41_FIXTURE_PATH="${PROJECT_SOURCE_DIR}/../t41-ptp/test/fixtures/t41-master.txt")
endforeach()
