cmake_minimum_required(VERSION 3.20)

# Before the first project(), as the driver's own CMakeLists.txt explains: the
# shared code has to be built for the same macOS and architecture as this.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS version")
endif()

set(AES67_DRIVER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../aes67-macos-driver"
    CACHE PATH "Directory holding the aes67-macos-driver package")

# The driver's number, as one release carries both packages. Raising it
# configures an existing build folder again.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${AES67_DRIVER_DIR}/VERSION.txt")
file(STRINGS "${AES67_DRIVER_DIR}/VERSION.txt" _release LIMIT_COUNT 1)
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" _release "${_release}")
project(aes67_linux_audio VERSION ${_release} LANGUAGES CXX)

# Instrumentation, once for the whole tree: see aes67-linux-ptpd.
#
#   -DAES67_SANITIZE=address,undefined   ASan and UBSan
#   -DAES67_SANITIZE=thread              ThreadSanitizer
#   -DAES67_COVERAGE=ON                  coverage counters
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

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# The network code is the macOS driver's, the part of it that builds on both
# systems (aes67_net_portable). Only that library is wanted here: no tests, no
# tools, no examples, and nothing of it installed.
option(BUILD_TESTS "Build the tests" ON)
# A function for its scope, so that what is switched off is off in there only.
function(add_network_library)
    foreach(unwanted BUILD_TESTS BUILD_EXAMPLES BUILD_TOOLS BUILD_PTP_DAEMON)
        set(${unwanted} OFF)
    endforeach()
    add_subdirectory(${AES67_DRIVER_DIR} ${CMAKE_CURRENT_BINARY_DIR}/aes67-driver
                     EXCLUDE_FROM_ALL)
endfunction()
if(NOT TARGET aes67_net_portable)
    add_network_library()
endif()

find_package(Threads REQUIRED)

# The resampler and its rate loop, which other programs can take on their own.
if(NOT TARGET aes67_resampler)
    add_subdirectory(src/resampler)
endif()

# Everything that does not need ALSA, which is nearly everything, builds and is
# tested on macOS too.
add_library(aes67_linux_audio STATIC
    src/CaptureStream.cpp
    src/CardRunner.cpp
    src/DescriptionSource.cpp
    src/Engines.cpp
    src/JsonKeys.cpp
    src/Options.cpp
    src/PlaybackStream.cpp
    src/PtpStreamClock.cpp
    src/ReceiverStream.cpp
    src/Rings.cpp
    src/SampleFormat.cpp
    src/SenderStream.cpp
    src/Service.cpp
    src/SessionBook.cpp
    src/Settings.cpp
    src/StatusPage.cpp
    src/StatusReport.cpp
    src/SystemStreamClock.cpp
)
target_include_directories(aes67_linux_audio PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${AES67_DRIVER_DIR})
target_link_libraries(aes67_linux_audio PUBLIC
    aes67_resampler aes67_net_portable aes67_ravenna aes67_core Threads::Threads)
target_compile_options(aes67_linux_audio PRIVATE -Wall -Wextra -Wpedantic -Wshadow)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(ALSA REQUIRED)
    add_library(aes67_alsa_card STATIC src/AlsaCard.cpp)
    target_link_libraries(aes67_alsa_card PUBLIC aes67_linux_audio ALSA::ALSA)
    target_compile_options(aes67_alsa_card PRIVATE -Wall -Wextra -Wpedantic -Wshadow)

    add_executable(aes67-audiod src/main.cpp)
    target_link_libraries(aes67-audiod PRIVATE aes67_alsa_card)
    target_compile_options(aes67-audiod PRIVATE -Wall -Wextra -Wpedantic -Wshadow)

    # A component of its own, because the driver package that is built in here
    # has install rules too, and none of its files belong in this package.
    install(TARGETS aes67-audiod RUNTIME DESTINATION bin COMPONENT audiod)
    install(FILES systemd/aes67-audiod.service
            DESTINATION lib/systemd/system COMPONENT audiod)
    install(FILES README.md examples/aes67-audiod.json
            DESTINATION share/doc/aes67-audiod COMPONENT audiod)

    # A .deb as aes67-linux-ptpd makes one, for the architecture it is built
    # on. It carries no script: nothing is enabled or started by installing it.
    set(CPACK_GENERATOR "DEB")
    set(CPACK_PACKAGE_NAME "aes67-audiod")
    set(CPACK_PACKAGE_VENDOR "JaumeAP")
    set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "AES67 streams in and out of an ALSA sound card")
    set(CPACK_PACKAGE_CONTACT "https://github.com/JaumeAP/AES67")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr/local")
    set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};aes67-audiod;audiod;/")
    set(CPACK_DEBIAN_PACKAGE_SECTION "sound")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    # Asked of dpkg-shlibdeps, as the ALSA library's package has another name
    # from Debian 13 on.
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    include(CPack)
else()
    message(STATUS "aes67-linux-audio: not Linux, building everything but the card and the program")
endif()

if(BUILD_TESTS)
    if(NOT DEFINED AES67_DOCTEST_DIR)
        set(AES67_DOCTEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../external/doctest/doctest"
            CACHE PATH "Directory holding doctest.h")
    endif()
    if(EXISTS "${AES67_DOCTEST_DIR}/doctest.h")
        if(NOT TARGET doctest_headers)
            add_library(doctest_headers INTERFACE)
            target_include_directories(doctest_headers INTERFACE ${AES67_DOCTEST_DIR})
        endif()
        enable_testing()

        # The names carry the program's, because a root build has other suites
        # called Resampler, Settings and so on.
        function(add_audiod_test suite label library)
            add_executable(TestAudiod${suite} Tests/Test${suite}.cpp)
            target_include_directories(TestAudiod${suite} PRIVATE Tests ../aes67-core/Tests)
            target_link_libraries(TestAudiod${suite} PRIVATE ${library} doctest_headers)
            target_compile_options(TestAudiod${suite} PRIVATE -Wall -Wextra)
            add_test(NAME Audiod.${suite} COMMAND TestAudiod${suite} ${ARGN})
            # They take seconds, but the simulated hours of audio take many
            # minutes under a sanitizer.
            set_tests_properties(Audiod.${suite} PROPERTIES LABELS ${label} TIMEOUT 1800)
        endfunction()

        # On its library alone, which has to do without the rest.
        add_audiod_test(Resampler unit aes67_resampler)
        foreach(suite SampleFormat RateLoop Settings DescriptionSource Status)
            add_audiod_test(${suite} unit aes67_linux_audio)
        endforeach()
        set(left_out)
        if(AES67_SANITIZE MATCHES "thread")
            set(left_out -tse=simulated-long)
        endif()
        add_audiod_test(Streams unit aes67_linux_audio ${left_out})
        target_compile_definitions(TestAudiodSettings PRIVATE
            AES67_EXAMPLE_FILE="${CMAKE_CURRENT_SOURCE_DIR}/examples/aes67-audiod.json")
        # Real sockets, over the loopback. On Linux it carries multicast after
        # `ip link set lo multicast on`.
        foreach(suite Clocks SessionBook Service)
            add_audiod_test(${suite} network aes67_linux_audio)
        endforeach()
        # The loopback sound card, snd-aloop. Nine minutes long, less with
        # AES67_LIVE_SECONDS, and left out with `ctest -LE alsa` where there is
        # no such module.
        if(TARGET aes67_alsa_card)
            add_audiod_test(AlsaLive alsa aes67_alsa_card)
            set_tests_properties(Audiod.AlsaLive PROPERTIES TIMEOUT 1200)
        endif()
    else()
        message(WARNING
            "${AES67_DOCTEST_DIR} is empty - run: git submodule update --init --recursive")
    endif()
endif()
