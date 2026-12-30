# CMakeLists.txt
# AES67 macOS Driver - Build #4
# Cross-platform build configuration

cmake_minimum_required(VERSION 3.20)

# CMAKE_OSX_ARCHITECTURES and CMAKE_OSX_DEPLOYMENT_TARGET only take effect if
# set before the first project()/enable_language() call — that's when CMake
# runs compiler/ABI detection for this platform. Set after, as these used to
# be, they're silently ignored: every target built arm64-only (the host's
# native architecture) targeting whatever macOS the build machine runs, not
# the "12.0" this project intends. CMAKE_HOST_SYSTEM_NAME rather than APPLE:
# the APPLE variable itself isn't set until after that same first project()
# call.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    # 13.0, matching the Manager app's LSMinimumSystemVersion and the Xcode
    # attribute below. It said 12.0 here and 13.0 in the other two, which is
    # three numbers for one decision.
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS version")
    set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64" CACHE STRING "Build architectures")
endif()

# Read version from VERSION.txt, and again when that changes
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION.txt")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION.txt" VERSION_STRING)
string(STRIP "${VERSION_STRING}" VERSION_STRING)
string(REGEX MATCH "([0-9]+)\\.([0-9]+)\\.([0-9]+)-build\\.([0-9]+)" _ "${VERSION_STRING}")
set(VERSION_MAJOR ${CMAKE_MATCH_1})
set(VERSION_MINOR ${CMAKE_MATCH_2})
set(VERSION_PATCH ${CMAKE_MATCH_3})
set(VERSION_BUILD ${CMAKE_MATCH_4})

project(AES67Driver
    VERSION ${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}
    LANGUAGES CXX
    DESCRIPTION "AES67/RAVENNA/Dante Audio Driver for macOS"
)

# Objective-C++ only where it is actually used: HALValidateAudioAccess.mm,
# the tool's own APPLE-gated target below -- the one .mm file in this whole
# package. Requiring OBJCXX unconditionally at the top made every configure
# ask for an Objective-C++ compiler even to build aes67_net and its tests on
# a platform with no Objective-C at all, which is exactly the "tests/tools
# build cross-platform" claim this file's own header comment makes.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    enable_language(OBJCXX)
endif()

message(STATUS "AES67 Driver Build #${VERSION_BUILD}")

# C++ Standard
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Sanitizer build (opt-in, verification only — NOT for the shipping driver).
# Configure a separate build dir with the sanitizers you want, then build the
# test targets and run ctest:
#
#   cmake -S . -B build-san -DAES67_SANITIZE="address,undefined"
#   cmake --build build-san --target TestSDPParser TestRTCPReceiverTable ...
#   ctest --test-dir build-san -E IntegrationAudioPath
#
# Use "thread" instead for data-race checking. macOS ASan has no leak detector
# (detect_leaks is unsupported); use the system `leaks --atExit -- <binary>`
# tool on a normal build for leaks. Applies to every C++ target; the Swift
# The Manager app, now packages/aes67-macos-manager, is unaffected.
set(AES67_SANITIZE "" CACHE STRING
    "Sanitizers to enable, e.g. address,undefined or thread (empty = none)")
if(AES67_SANITIZE)
    message(STATUS "Sanitizers enabled: ${AES67_SANITIZE}")
    add_compile_options(-fsanitize=${AES67_SANITIZE} -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${AES67_SANITIZE})
    # The core and the profiles, built as subdirectories below, inherit these
    # and would otherwise apply them a second time.
    set_property(GLOBAL PROPERTY AES67_INSTRUMENTATION_APPLIED ON)
endif()

# Source-based coverage, opt-in and in its own build dir:
#   cmake -S . -B build-cov -DAES67_COVERAGE=ON && cmake --build build-cov
#   scripts/coverage.sh
# Kept out of the default build because instrumented binaries are slower and
# emit a .profraw per run, which would pollute a normal build tree.
option(AES67_COVERAGE "Instrument for llvm-cov source-based coverage" OFF)
if(AES67_COVERAGE)
    message(STATUS "Coverage instrumentation enabled")
    add_compile_options(-fprofile-instr-generate -fcoverage-mapping -g -O0)
    add_link_options(-fprofile-instr-generate -fcoverage-mapping)
    # This package instruments for llvm-cov; aes67-core, aes67-profiles and
    # aes67-ravenna, added below as subdirectories, would otherwise add gcov's
    # --coverage on top of it from their own block. The two together emit
    # neither .profraw nor .gcda, which is what "no .profraw produced - was the
    # build instrumented?" was.
    set_property(GLOBAL PROPERTY AES67_INSTRUMENTATION_APPLIED ON)
endif()

# Build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# macOS specific settings (architectures/deployment target are set above,
# before project() — see the comment there)
if(APPLE)
    # Enable Hardened Runtime for notarization
    set(CMAKE_XCODE_ATTRIBUTE_ENABLE_HARDENED_RUNTIME YES)

    # Code signing (set to "-" for ad-hoc signing during development)
    set(CMAKE_XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "-" CACHE STRING "Code signing identity")
    set(CMAKE_XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "" CACHE STRING "Development team ID")
endif()

# Compiler flags
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang")
    add_compile_options(
        -Wall -Wextra -Wpedantic
        -Wno-unused-parameter
        -Wno-missing-field-initializers
    )
    # Debug flags
    set(CMAKE_CXX_FLAGS_DEBUG "-g -O0")
    # Release flags
    set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
endif()

# ============================================================================
# Dependencies
# ============================================================================

# Check if ASPL submodule exists and has the required headers. Headers live
# under include/aspl/, not aspl/ directly — the submodule ships a normal
# include/ layout, it isn't flattened at the repo root.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/libASPL/include/aspl/Device.hpp")
    set(ASPL_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/libASPL/include")
    message(STATUS "Using ASPL from submodule: ${ASPL_INCLUDE_DIR}")
    set(ASPL_FOUND TRUE)
    set(ASPL_LIBRARY "")
    # Not header-only: it ships 23 .cpp files under src/ that any target using
    # aspl::Device/aspl::Plugin (virtual classes) must compile in directly, or
    # linking fails on missing vtables. Globbed into ASPL_SOURCES rather than
    # add_subdirectory() — the submodule's own CMakeLists.txt runs
    # `git describe` for its version tag and pulls in its own tests/docs
    # options, which don't apply here.
    file(GLOB ASPL_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/external/libASPL/src/*.cpp")
else()
    # Find libASPL (header-only library) in system locations
    find_path(ASPL_INCLUDE_DIR aspl/Plugin.hpp
        PATHS
            /usr/local/include
            /opt/homebrew/include
    )

    # Also find libASPL static library
    find_library(ASPL_LIBRARY ASPL
        PATHS
            /usr/local/lib
            /opt/homebrew/lib
    )

    if(NOT ASPL_INCLUDE_DIR)
        message(WARNING "libASPL not found — driver and examples will be skipped")
        set(ASPL_FOUND FALSE)
        set(ASPL_INCLUDE_DIR "")
    else()
        message(STATUS "Found libASPL: ${ASPL_INCLUDE_DIR}")
        set(ASPL_FOUND TRUE)
    endif()
endif()

# ============================================================================
# Shared Library
# ============================================================================

# The driver's own translation units: the AudioServerPlugIn itself, plus the
# parts of the network engine that are genuinely macOS — CoreAudio clock
# sources, the Accelerate codec, the PTP clock built on them. Everything
# portable it needs comes from the aes67_net library below, which it links
# rather than recompiles: the two lists used to name the same twenty files and
# drifted independently (2026-09-04 audit).
set(DRIVER_SOURCES
    Driver/AES67Device.cpp
    Driver/AES67IOHandler.cpp
    Driver/AudioThreadPriority.cpp
    Driver/DeviceActivation.cpp
    NetworkEngine/RTP/PCMCodec.cpp
    NetworkEngine/PTP/PTPClock.cpp
    NetworkEngine/PTP/PTPDInterface.cpp
    NetworkEngine/PTP/PTPArbitrator.cpp
    NetworkEngine/PTP/CoreAudioClockSource.cpp
    NetworkEngine/PTP/AudioClockDeviceList.cpp
)

# ============================================================================
# The platform-free core
# ============================================================================
#
# What used to be AES67_CORE_SOURCES here now lives in packages/aes67-core. The
# reason for moving it out rather than exposing it
# from inside: while the core lived here, every other implementation that wanted
# a jitter buffer or an SDP parser had to consume a macOS driver. The firmware,
# a Linux daemon and this driver are peers.
#
# What stays here is what is genuinely macOS -- the AudioServerPlugIn, libASPL,
# the CoreAudio clock sources, the Accelerate codec -- plus the socket layer in
# AES67_NET_SOURCES, which is portable in practice but is not the core's
# business.
# Its tests used to be forced off here, on the grounds that they ran in the
# core's own repository against its own gate. There is no other repository
# now: the core is a package in this tree, and off meant nobody built its
# nineteen suites at all. They are on, and EXCLUDE_FROM_ALL is gone with them
# -- a registered test whose binary the default build skips is a ctest
# failure waiting to happen.
# The core is a sibling package in this monorepo now, not a submodule, so the
# subdirectory sits outside this directory and needs its own binary dir.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../aes67-core
                 ${CMAKE_CURRENT_BINARY_DIR}/aes67-core)

# RAVENNA's session layer, for the mDNS responder that advertises the NMOS
# node. Library only: its tool and tests run in its own gate.
set(AES67_RAVENNA_TOOLS_AND_TESTS OFF CACHE BOOL "" FORCE)
if(NOT TARGET aes67_ravenna)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../aes67-ravenna
                     ${CMAKE_CURRENT_BINARY_DIR}/aes67-ravenna)
endif()

# Includes are written relative to the repository root now, not to the file
# doing the including. That became necessary when the core moved out: a header
# that says "Shared/Types.h" resolves the same whether Shared/ is here or in
# external/aes67-core, while "../Shared/Types.h" only resolved while the two
# sat side by side.
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

set(AES67_NET_SOURCES
    Shared/ResourceCleanupManager.cpp
    NetworkEngine/NetworkUtils.cpp
    NetworkEngine/NetworkInterfaceDetection.cpp
    NetworkEngine/StreamManager.cpp
    NetworkEngine/RTP/SimpleRTP.cpp
    NetworkEngine/RTP/RTPReceiver.cpp
    NetworkEngine/RTP/RTPTransmitter.cpp
    NetworkEngine/PTP/PTPSlave.cpp
    NetworkEngine/PTP/PTPSlaveSockets.cpp
    NetworkEngine/PTP/PTPService.cpp
    NetworkEngine/PTP/PTPMaster.cpp
    NetworkEngine/PTP/PTPPeerObserver.cpp
    NetworkEngine/Discovery/SAPListener.cpp
    NetworkEngine/Discovery/DiscoveryBridge.cpp
    NetworkEngine/Discovery/SessionDirectory.cpp
    NetworkEngine/Discovery/RTSPSessionDiscovery.cpp
    NetworkEngine/Discovery/MDNSBrowser.cpp
    NetworkEngine/Discovery/RTSPServer.cpp
    NetworkEngine/Discovery/SAPAnnouncer.cpp
    NetworkEngine/Discovery/RTCPMonitor.cpp
    NetworkEngine/Discovery/RTSPClient.cpp
    NetworkEngine/Discovery/RTSPCodec.cpp
    NetworkEngine/Discovery/ConnectionAPIServer.cpp
    NetworkEngine/Discovery/NodeAPIRouter.cpp
    NetworkEngine/Discovery/NodeAdvertiser.cpp
    NetworkEngine/Discovery/NMOSRegistrationClient.cpp
    NetworkEngine/Discovery/SDPFetcher.cpp
)

add_library(aes67_net STATIC ${AES67_NET_SOURCES})
target_link_libraries(aes67_net PUBLIC aes67_core aes67_ravenna)
# The driver is a bundle, so everything linked into it has to be relocatable.
set_target_properties(aes67_net PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT APPLE)
    # Two of its sources need macOS; aes67_net_portable below is the rest.
    set_target_properties(aes67_net PROPERTIES EXCLUDE_FROM_ALL ON)
endif()

# The part of the network layer that builds on Linux as well as on macOS: the
# RTP sender and receiver, both sides of PTP, SAP, RTSP and what they stand
# on. A program on Linux links this and gets the same code the driver runs, so
# a fix made here reaches both.
#
# What is still macOS only, and why: StreamManager needs PTPClock, whose
# arbitrator reads CoreAudio devices; NMOSRegistrationClient hashes with
# CommonCrypto; MDNSBrowser asks the system's Bonjour responder; and
# DiscoveryBridge, NodeAdvertiser and the connection API have no user outside
# the driver yet.
set(AES67_NET_PORTABLE_SOURCES
    Driver/AudioThreadPriority.cpp
    NetworkEngine/NetworkUtils.cpp
    NetworkEngine/NetworkInterfaceDetection.cpp
    NetworkEngine/RTP/PCMCodec.cpp
    NetworkEngine/RTP/SimpleRTP.cpp
    NetworkEngine/RTP/RTPReceiver.cpp
    NetworkEngine/RTP/RTPTransmitter.cpp
    NetworkEngine/PTP/PTPSlave.cpp
    NetworkEngine/PTP/PTPSlaveSockets.cpp
    NetworkEngine/PTP/PTPMaster.cpp
    NetworkEngine/PTP/PTPService.cpp
    NetworkEngine/PTP/PTPPeerObserver.cpp
    NetworkEngine/Discovery/RTCPMonitor.cpp
    NetworkEngine/Discovery/SAPListener.cpp
    NetworkEngine/Discovery/SessionDirectory.cpp
    NetworkEngine/Discovery/RTSPServer.cpp
    NetworkEngine/Discovery/SAPAnnouncer.cpp
    NetworkEngine/Discovery/RTSPClient.cpp
    NetworkEngine/Discovery/RTSPCodec.cpp
    NetworkEngine/Discovery/SDPFetcher.cpp
)
add_library(aes67_net_portable STATIC ${AES67_NET_PORTABLE_SOURCES})
target_link_libraries(aes67_net_portable PUBLIC aes67_core aes67_ravenna)
set_target_properties(aes67_net_portable PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(APPLE)
    target_link_libraries(aes67_net_portable PUBLIC "-framework Accelerate")
endif()


# ============================================================================
# AudioServerPlugIn Bundle (macOS only)
# ============================================================================

if(APPLE AND ASPL_FOUND)
    # Create driver bundle
    add_library(AES67Driver MODULE
        ${DRIVER_SOURCES}
        ${ASPL_SOURCES}
        Driver/PlugInMain.cpp  # AudioServerPlugIn entry point
    )

    target_include_directories(AES67Driver PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    # SYSTEM: libASPL's headers are not ours to fix, and their warnings drown
    # out the ones that are. Same reason the firmware passes -isystem for the
    # Teensy core headers.
    target_include_directories(AES67Driver SYSTEM PRIVATE ${ASPL_INCLUDE_DIR})

    # The 23 .cpp files under external/libASPL/src are compiled into this
    # target directly (see the ASPL_SOURCES comment above), and -isystem does
    # nothing for a file being compiled rather than included: on its own it
    # left 214 of the build's 286 warnings coming out of vendored code. They
    # are silenced at the source, not project-wide.
    set_source_files_properties(${ASPL_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")

    target_link_libraries(AES67Driver PRIVATE
        aes67_net    # brings aes67_core with it (PUBLIC link above)
        ${ASPL_LIBRARY}
        # ptpd_obj disabled - using stub PTP implementation
        "-framework CoreAudio"
        "-framework CoreFoundation"
        "-framework AudioToolbox"
        "-framework Accelerate"
    )

    # Bundle properties
    set_target_properties(AES67Driver PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION "driver"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Driver/Info.plist.in"
        MACOSX_BUNDLE_BUNDLE_NAME "AES67"
        MACOSX_BUNDLE_BUNDLE_VERSION "${VERSION_BUILD}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.aes67driver.audiodevice"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.aes67driver.audiodevice"
        XCODE_ATTRIBUTE_MACOSX_DEPLOYMENT_TARGET "13.0"
        OSX_DEPLOYMENT_TARGET "13.0"
    )

    # Install to standard location
    install(TARGETS AES67Driver
        LIBRARY DESTINATION "/Library/Audio/Plug-Ins/HAL"
        BUNDLE DESTINATION "/Library/Audio/Plug-Ins/HAL"
    )
endif()

# ============================================================================
# Manager App
# ============================================================================
# Not here any more. The SwiftUI app is packages/aes67-macos-manager, its own
# package: it embeds what this one builds -- AES67Driver.driver and aes67ptpd
# -- and is built by its own build.sh from a Swift toolchain this package does
# not need. The monorepo's root CMakeLists adds it after this one and points it
# at this binary directory.

# ============================================================================
# Tests
# ============================================================================

option(BUILD_TESTS "Build unit tests" ON)

if(BUILD_TESTS)
    enable_testing()
    if(APPLE)
        add_subdirectory(Tests)
    else()
        add_subdirectory(Tests/portable)
    endif()
endif()

# ============================================================================
# Examples
# ============================================================================

option(BUILD_EXAMPLES "Build example programs" ON)

if(BUILD_EXAMPLES)
    add_subdirectory(Examples)
endif()

# ============================================================================
# Privileged PTP daemon
# ============================================================================

# Measures the network's PTP clock for every process of the Mac, on UDP 319/320,
# and goes on when Core Audio restarts; the plugin reads the result over a
# Unix-domain socket. macOS lets any user bind those ports, so without the
# daemon the plugin measures the clock itself. Built by default; the Manager
# carries it with its LaunchDaemon plist and registers it. On Linux that job is
# packages/aes67-linux-ptpd's.
option(BUILD_PTP_DAEMON "Build the privileged PTP daemon (aes67ptpd)" ON)

if(APPLE AND BUILD_PTP_DAEMON)
    add_executable(aes67ptpd Daemon/aes67ptpd.cpp)
    target_include_directories(aes67ptpd PRIVATE ${PROJECT_SOURCE_DIR})
    target_link_libraries(aes67ptpd PRIVATE aes67_net)
    target_compile_features(aes67ptpd PRIVATE cxx_std_17)
endif()

# ============================================================================
# Tools
# ============================================================================

option(BUILD_TOOLS "Build test and debugging tools" ON)

if(BUILD_TOOLS)
    if(APPLE)
        add_subdirectory(Tools)
    else()
        # All but AES67LiveDaemonInterop link aes67_net, so here a tool is
        # built when it is asked for by name.
        add_subdirectory(Tools EXCLUDE_FROM_ALL)
    endif()
endif()

# ============================================================================
# Documentation
# ============================================================================

find_package(Doxygen QUIET)

if(DOXYGEN_FOUND)
    set(DOXYGEN_IN ${CMAKE_CURRENT_SOURCE_DIR}/Docs/Doxyfile.in)
    set(DOXYGEN_OUT ${CMAKE_CURRENT_BINARY_DIR}/Doxyfile)
    configure_file(${DOXYGEN_IN} ${DOXYGEN_OUT} @ONLY)

    add_custom_target(docs
        COMMAND ${DOXYGEN_EXECUTABLE} ${DOXYGEN_OUT}
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        COMMENT "Generating API documentation with Doxygen"
        VERBATIM
    )
else()
    message(STATUS "Doxygen not found — 'make docs' target will not be available")
endif()

# ============================================================================
# Installation
# ============================================================================

# Install README and documentation
install(FILES
    README.md
    VERSION.txt
    DESTINATION share/doc/AES67Driver
)

# Install example SDP files
install(DIRECTORY Docs/Examples/
    DESTINATION share/doc/AES67Driver/examples
    FILES_MATCHING PATTERN "*.sdp"
)

# ============================================================================
# Package
# ============================================================================

set(CPACK_PACKAGE_NAME "AES67Driver")
set(CPACK_PACKAGE_VENDOR "AES67 Driver")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "AES67 Audio Driver for macOS")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}.${VERSION_BUILD}")
set(CPACK_PACKAGE_VERSION_MAJOR ${VERSION_MAJOR})
set(CPACK_PACKAGE_VERSION_MINOR ${VERSION_MINOR})
set(CPACK_PACKAGE_VERSION_PATCH ${VERSION_PATCH})

if(APPLE)
    # A disk image holding the app, not a package that installs system files:
    # everything privileged is put down by the app itself. See the `dmg`
    # target above; CPack is left configured for anyone running it by hand.
    set(CPACK_GENERATOR "DragNDrop")
endif()

include(CPack)

# ============================================================================
# Summary
# ============================================================================

message(STATUS "")
message(STATUS "AES67 Driver Configuration:")
message(STATUS "  Version: ${PROJECT_VERSION} (Build #${VERSION_BUILD})")
message(STATUS "  Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "  C++ compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
if(APPLE)
    message(STATUS "  macOS deployment target: ${CMAKE_OSX_DEPLOYMENT_TARGET}")
    message(STATUS "  Architectures: ${CMAKE_OSX_ARCHITECTURES}")
endif()
message(STATUS "  RTP: SimpleRTP (minimal implementation)")
message(STATUS "  libASPL: ${ASPL_INCLUDE_DIR}")
message(STATUS "  PTP: IEEE 1588 slave-only (PTPSlave.cpp, stub fallback available)")
message(STATUS "  Manager App: ManagerApp target (SwiftUI)")
message(STATUS "  Delivery: make dmg")
message(STATUS "  Tests: ${BUILD_TESTS}")
message(STATUS "  Examples: ${BUILD_EXAMPLES}")
message(STATUS "")
