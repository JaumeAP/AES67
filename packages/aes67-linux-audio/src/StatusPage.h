//
// StatusPage.h
// AES67 Linux audio
//
// http://127.0.0.1:<port>/status, for programs on this host only. It answers
// GET and nothing else: there is nothing here to control.
//
// On a thread of its own, because HttpServer waits for a slow client for as
// long as ten seconds and the streams cannot.
//
#pragma once

#include "Ravenna/HttpServer.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace AES67::LinuxAudio {

class StatusPage {
public:
    StatusPage();
    ~StatusPage();
    StatusPage(const StatusPage&) = delete;
    StatusPage& operator=(const StatusPage&) = delete;

    /// Port 0 takes any that is free, for a test; see port().
    bool start(uint16_t port, std::string& error);
    void stop();

    /// Goes over to this port, 0 for no page, and stays where it is when that
    /// is there. One that could not be had is tried again by asking again.
    bool goTo(uint16_t port, std::string& error);

    uint16_t port() const { return server_.port(); }  ///< 0 while there is none

    /// What the next request is answered with.
    void show(std::string json);

private:
    Ravenna::ApiResponse answer(const std::string& method, const std::string& path);

    Ravenna::HttpServer server_;
    std::mutex mutex_;
    std::string json_{"{}\n"};
    std::atomic<bool> running_{false};
    std::thread thread_;
};

}  // namespace AES67::LinuxAudio
