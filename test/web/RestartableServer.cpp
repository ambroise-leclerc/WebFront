// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-05
//
// WebFront — tests/web
// Role: The application behind RestartableServer.
// Thread: thread-safe | Alloc: unrestricted
// LLM: test support; it answers pageId() with the identity the page announced

#include "RestartableServer.hpp"

#include <webfront/WebFront.hpp>

#include <thread>
#include <utility>

namespace webfront::test {

struct RestartableServer::Instance {
    WebFront    app;
    std::thread server;
    explicit Instance(WebFrontConfig config) : app(std::move(config)) {
        app.cppFunction("pageId", [](WebFront::UI ui) {
            return ui.pageId();
        });
        server = std::thread{[this] {
            app.run();
        }};
    }
    ~Instance() {
        app.stop();
        server.join();
    }
    Instance(const Instance&)            = delete;
    Instance& operator=(const Instance&) = delete;
};

RestartableServer::RestartableServer()  = default;
RestartableServer::~RestartableServer() = default;

std::string RestartableServer::start(const std::string& port, const std::string& origin) {
    instance.reset();
    WebFrontConfig config{.port = port};
    config.contentPolicy.bridgeAllowedOrigins = {origin};
    instance                                  = std::make_unique<Instance>(std::move(config));
    return std::string{instance->app.port()};
}

void RestartableServer::stop() {
    instance.reset();
}

}  // namespace webfront::test
