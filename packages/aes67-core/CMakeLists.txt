cmake_minimum_required(VERSION 3.20)
project(aes67_core LANGUAGES CXX)

# Instrumentation, for the analysis half of the gate. Both are off by default
# and both are applied once for the whole tree: a package built as another's
# subdirectory inherits the flags from the directory that set them, and this
# property is what stops it adding them a second time.
#
#   -DAES67_SANITIZE=address,undefined   ASan and UBSan, in build-san
#   -DAES67_COVERAGE=ON                  gcov counters, in build-cov
set(AES67_SANITIZE "" CACHE STRING "Sanitizers to build with, e.g. address,undefined")
option(AES67_COVERAGE "Build with coverage counters" OFF)
get_property(_aes67_instrumented GLOBAL PROPERTY AES67_INSTRUMENTATION_APPLIED)
if(NOT _aes67_instrumented)
    set_property(GLOBAL PROPERTY AES67_INSTRUMENTATION_APPLIED ON)
    if(AES67_SANITIZE)
        message(STATUS "Sanitizers enabled: ${AES67_SANITIZE}")
        add_compile_options(-fsanitize=${AES67_SANITIZE} -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=${AES67_SANITIZE})
    endif()
    if(AES67_COVERAGE)
        message(STATUS "Coverage counters enabled")
        add_compile_options(--coverage -O0 -g)
        add_link_options(--coverage)
    endif()
endif()

# Platform-free by construction, and checked: see scripts/check-platform-free.sh
# and the README. Nothing here may include an Apple framework, a socket header
# or anything else that assumes an operating system -- that is the whole reason
# this library was split out of aes67-macos-driver rather than being consumed
# from inside it, where "the base" would have meant "the macOS one". The script
# names the one header that is here for others and may, OwnMulticastOnly.h.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(aes67_core
    Shared/Types.cpp
    Shared/Config.cpp
    Shared/NonBlockingLogger.cpp
    Shared/ErrorRecoveryManager.cpp
    Driver/SDPFields.cpp
    Driver/SDPParser.cpp
    Driver/SDPWriter.cpp
    NetworkEngine/PTP/PTPProtocolTypes.cpp
    NetworkEngine/StreamChannelMapper.cpp
    NetworkEngine/StreamConfig.cpp
    NetworkEngine/TextStore.cpp
    NetworkEngine/DeviceChannelSettings.cpp
    NetworkEngine/AmplifierUnitSettings.cpp
    NetworkEngine/NetworkErrorHandler.cpp
    NetworkEngine/DoPDecoder.cpp
    NetworkEngine/RTP/LockFreeCircularJitterBuffer.cpp
    NetworkEngine/RTP/LockFreePacketPool.cpp
    NetworkEngine/RTP/BufferStatusMonitor.cpp
    NetworkEngine/RTP/PacketPacer.cpp
    NetworkEngine/JsonFields.cpp
    NetworkEngine/DiscoverySettings.cpp
    NetworkEngine/NMOSSettings.cpp
    NetworkEngine/PTP/PTPMasterSettings.cpp
    NetworkEngine/PTP/PTPSettingsMapping.cpp
    NetworkEngine/PTP/CustomSys.cpp
)

# Two packages this one reads rather than copies.
#
# The profiles -- compatibility, Dolby per-model, PTP -- are their own package:
# they are tables of numbers that both this core and the Teensy firmware have
# to agree on, and a table living inside one implementation is a table the
# other one copies. See packages/aes67-profiles.
#
# The 1588 dataset comparison comes from the Teensy PTP library rather than
# being written twice; see NetworkEngine/PTP/PTPProtocolTypes.h. Only that one
# header is reached, and it is plain data plus a pure function -- the
# platform-free contract still holds, and check-platform-free.sh follows the
# include to prove it.
set(AES67_T41_PTP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../t41-ptp/src"
    CACHE PATH "Directory holding the Teensy PTP library's headers")
set(AES67_PROFILES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../aes67-profiles"
    CACHE PATH "Directory holding the profiles package")

if(NOT TARGET aes67_profiles)
    add_subdirectory(${AES67_PROFILES_DIR} ${CMAKE_CURRENT_BINARY_DIR}/aes67-profiles)
endif()

target_include_directories(aes67_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${AES67_T41_PTP_DIR}
)

target_link_libraries(aes67_core PUBLIC aes67_profiles)

# LockFreePacketPool swaps a sixteen-byte tagged pointer. GCC on Linux calls
# libatomic for that width instead of emitting the instruction, and does not
# link it by itself.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(aes67_core PUBLIC atomic)
endif()
target_compile_options(aes67_core PRIVATE -Wall -Wextra -Wpedantic -Wshadow
    -Wno-unused-parameter -Wno-missing-field-initializers)

option(AES67_CORE_TESTS "Build the test suites" ON)
if(AES67_CORE_TESTS)
    enable_testing()

    # doctest lives once, at the root of the monorepo, and the root
    # CMakeLists defines the target. This branch is what makes the package
    # still configure on its own, outside the tree.
    if(NOT DEFINED AES67_DOCTEST_DIR)
        set(AES67_DOCTEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../external/doctest/doctest")
    endif()
    if(NOT EXISTS "${AES67_DOCTEST_DIR}/doctest.h")
        message(WARNING "${AES67_DOCTEST_DIR} is empty - run: git submodule update --init --recursive")
    endif()
    if(NOT TARGET doctest_headers)
        add_library(doctest_headers INTERFACE)
        target_include_directories(doctest_headers INTERFACE ${AES67_DOCTEST_DIR})
    endif()

    # doctest suites: written here, or migrated as their code moved.
    # StreamConfig is the one suite that reaches the NetworkUtils seam -- see
    # the README -- so it, and only it, links the test double that fills it.
    set(AES67_SEAM_STUB Tests/support/NetworkUtilsStub.cpp)

    # support/ headers shared with the packages that consume this one.
    include_directories(${CMAKE_CURRENT_SOURCE_DIR}/Tests)

    foreach(suite SDPParser SDPStandards NonBlockingLogger Types RTPHeader PacketBudget PacketPacer DiscardTogether RingsInStep SequenceTracker PlayoutCursor PlayoutTiming SourceFilter MediaClock SenderTimestamp DoPDecoder AmplifierUnit ChannelMapper DeviceChannelSettings DiscoverySettings NetworkErrorHandler NMOSSettings PTPMasterSettings PTPSettingsMapping LockFreeJitterBuffer StreamConfig TextStore UnloadedStreams SinkFollow InteropSDP RingBuffer RingBufferTiming PTPPeerTable PTPProtocolTypes PTPForeignMasterTable PTPOffsetTracker PTPLockedOffset PTPLockedOffsetTiming PTPExchangeState PTPPathDelayFilter PTPPeerDelayExchange RTCPReceiverTable JsonText DebugLog SDPTiming)
        set(extra_sources "")
        if(suite STREQUAL "StreamConfig")
            set(extra_sources ${AES67_SEAM_STUB})
        endif()
        add_executable(Test${suite} Tests/Test${suite}.cpp ${extra_sources})
        target_link_libraries(Test${suite} PRIVATE aes67_core doctest_headers)
        add_test(NAME ${suite} COMMAND Test${suite})
        set_tests_properties(${suite} PROPERTIES LABELS "unit" TIMEOUT 60)
    endforeach()
    # It simulates minutes of audio, and a Debug build under AddressSanitizer
    # takes longer than the rest's limit on a slow machine.
    set_tests_properties(PlayoutTiming PROPERTIES TIMEOUT 240)

    # The interop suite reads its fixtures from disk rather than embedding
    # them: they are other people's output, and a file that can be diffed
    # against the daemon's is worth more than a string literal.
    target_compile_definitions(TestInteropSDP PRIVATE
        AES67_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Tests/fixtures")
    # The Manager reads the same clock domain cases.
    target_compile_definitions(TestSDPStandards PRIVATE
        AES67_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Tests/fixtures")

    # The parsers, fed what nobody wrote a test for: Tests/fuzz/FuzzParsers.cpp.
    # Not a CTest test -- the gate runs it under AES67_ANALYSE=1, in the
    # sanitizer build, with an iteration count. -DAES67_LIBFUZZER=ON builds the
    # coverage-guided form instead, for a clang that ships the runtime.
    option(AES67_LIBFUZZER "Build the fuzz harness against libFuzzer" OFF)
    add_executable(FuzzCoreParsers Tests/fuzz/FuzzParsers.cpp)
    target_link_libraries(FuzzCoreParsers PRIVATE aes67_core)
    if(AES67_LIBFUZZER)
        target_compile_definitions(FuzzCoreParsers PRIVATE FUZZ_LIBFUZZER=1)
        target_compile_options(FuzzCoreParsers PRIVATE -fsanitize=fuzzer)
        target_link_options(FuzzCoreParsers PRIVATE -fsanitize=fuzzer)
    endif()

    set_tests_properties(InteropSDP PROPERTIES LABELS "unit;interop")

    # The ring buffer has two suites, and so has the locked offset: what it
    # does, and what it does under several threads and a clock. The second is
    # labelled for what it is, so a consumer that wants only the deterministic
    # ones can exclude it.
    set_tests_properties(RingBufferTiming PTPLockedOffsetTiming SDPTiming
        PROPERTIES LABELS "unit;timing")
endif()
