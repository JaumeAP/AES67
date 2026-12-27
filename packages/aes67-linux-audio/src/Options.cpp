#include "Options.h"

namespace AES67::LinuxAudio {

std::string usage() {
    return "aes67-audiod [--config FILE] [--check]\n"
           "\n"
           "Receives and sends AES67 streams and plays and captures them through ALSA.\n"
           "\n"
           "  --config FILE  the configuration, /etc/aes67/aes67-audiod.json otherwise\n"
           "  --check        read the configuration, say whether it is good, and stop\n"
           "  --help         this\n"
           "\n"
           "SIGHUP reads the configuration again; SIGTERM and SIGINT stop.\n";
}

bool parseOptions(int argc, const char* const* argv, Options& options, std::string& error) {
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--check") {
            options.checkOnly = true;
        } else if (option == "--help" || option == "-h") {
            options.help = true;
        } else if (option == "--config") {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                error = "--config needs a file";
                return false;
            }
            options.configPath = argv[++i];
        } else {
            error = "unknown option " + option;
            return false;
        }
    }
    return true;
}

}  // namespace AES67::LinuxAudio
