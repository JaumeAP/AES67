#include "StatusPage.h"

#include <chrono>
#include <utility>

namespace AES67::LinuxAudio {

StatusPage::StatusPage()
    : server_([this](const std::string& method, const std::string& path, const std::string&) {
          return answer(method, path);
      }) {}

StatusPage::~StatusPage() { stop(); }

bool StatusPage::start(uint16_t port, std::string& error) {
    if (!server_.start(port, error, Ravenna::ListenOn::ThisHostOnly)) return false;
    running_.store(true);
    thread_ = std::thread([this] {
        while (running_.load()) {
            server_.service();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    });
    return true;
}

void StatusPage::stop() {
    running_.store(false);
    if (thread_.joinable()) thread_.join();
    server_.stop();
}

bool StatusPage::goTo(uint16_t port, std::string& error) {
    if (port == this->port()) return true;
    stop();
    return port == 0 || start(port, error);
}

void StatusPage::show(std::string json) {
    const std::lock_guard<std::mutex> lock(mutex_);
    json_ = std::move(json);
}

Ravenna::ApiResponse StatusPage::answer(const std::string& method, const std::string& path) {
    Ravenna::ApiResponse response;
    response.contentType = "text/plain";
    if (path != "/status") {
        response.status = 404;
        response.body = "only /status is here\n";
    } else if (method != "GET") {
        response.status = 405;
        response.body = "only GET\n";
    } else {
        const std::lock_guard<std::mutex> lock(mutex_);
        response.status = 200;
        response.contentType = "application/json";
        response.body = json_;
    }
    return response;
}

}  // namespace AES67::LinuxAudio
