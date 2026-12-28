//
// main.cpp
// AES67 Linux audio
//
// aes67-audiod: reads the configuration, puts the real parts into the service
// and calls it four times a second until told to stop.
//
#include "AlsaCard.h"
#include "NetworkEngine/NetworkUtils.h"
#include "NetworkEngine/PTP/PTPPortNumbers.h"
#include "Options.h"
#include "PtpStreamClock.h"
#include "Service.h"
#include "StatusPage.h"
#include "StatusReport.h"
#include "SystemStreamClock.h"

#include <net/if.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <iostream>

using namespace AES67;
using namespace AES67::LinuxAudio;

namespace {

constexpr long kTickNs = 250'000'000;

std::unique_ptr<StreamClock> makeClock(const Settings& settings) {
    if (!settings.clock.ptp) return std::make_unique<SystemStreamClock>(settings.clock);
    PTPSlaveConfig config;
    config.interfaceName = settings.interfaceName;
    config.domain = static_cast<uint8_t>(settings.clock.domain);
    // aes67-ptpd, on the same interface, is port 1 of the same clock.
    config.portNumber = kSlaveOnlyPortNumber;
    return std::make_unique<PtpStreamClock>(config);
}

NetworkPlace placeOf(const std::string& interfaceName) {
    return {NetworkUtils::getInterfaceIP(interfaceName), if_nametoindex(interfaceName.c_str())};
}

/// The signals this program answers to, blocked in every thread, so that they
/// arrive where they are waited for and nowhere else.
sigset_t blockSignals() {
    // A status client that goes away while it is answered must not end this.
    std::signal(SIGPIPE, SIG_IGN);
    sigset_t signals;
    sigemptyset(&signals);
    for (const int one : {SIGTERM, SIGINT, SIGHUP}) sigaddset(&signals, one);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    return signals;
}

void openPage(StatusPage& page, uint16_t port) {
    std::string error;
    if (!page.goTo(port, error)) {
        // The streams matter more than the page about them.
        std::cerr << "no status page: " << error << '\n';
    }
}

/// SIGHUP: another configuration, or the one that runs if it is no good.
void reload(const std::string& path, Service& service, StatusPage& page) {
    std::string error;
    auto settings = readSettings(path, error);
    if (!settings) {
        std::cerr << path << ": " << error << "; keeping the configuration that runs\n";
        return;
    }
    openPage(page, settings->statusPort);
    const bool all = service.apply(std::move(*settings));
    std::cout << path << " read again; "
              << (all ? "everything starts again" : "the streams that differ start again") << '\n';
}

int run(const std::string& path, Settings settings) {
    const sigset_t signals = blockSignals();
    StatusPage page;
    openPage(page, settings.statusPort);
    Service service(std::move(settings), {makeAlsaPlayback, makeAlsaCapture, makeClock,
                                          placeOf});
    StatusLog log;
    while (true) {
        service.tick(Service::Clock::now());
        const ServiceStatus status = service.status();
        for (const std::string& line : log.changes(status)) std::cout << line << '\n';
        std::cout.flush();
        page.show(statusJson(status));

        const timespec tick{0, kTickNs};
        const int got = sigtimedwait(&signals, nullptr, &tick);
        if (got == SIGTERM || got == SIGINT) break;
        if (got == SIGHUP) reload(path, service, page);
    }
    std::cout << "stopping" << std::endl;
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    ::setvbuf(stdout, nullptr, _IOLBF, 0);
    Options options;
    std::string error;
    if (!parseOptions(argc, argv, options, error)) {
        std::cerr << error << "\n\n" << usage();
        return 2;
    }
    if (options.help) {
        std::cout << usage();
        return 0;
    }
    auto settings = readSettings(options.configPath, error);
    if (!settings) {
        std::cerr << options.configPath << ": " << error << '\n';
        return 1;
    }
    if (options.checkOnly) {
        std::cout << options.configPath << ": good, " << settings->receivers.size()
                  << " receivers and " << settings->senders.size() << " senders\n";
        return 0;
    }
    return run(options.configPath, std::move(*settings));
}
