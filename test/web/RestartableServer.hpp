// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-05
//
// WebFront — tests/web
// Role: A second application a spec stops and starts again on its port, to reconnect a bridge to it.
// Thread: thread-safe | Alloc: unrestricted
// LLM: test support; its own translation unit, so that JasmineTest.cpp does not instantiate a second application type

#pragma once
#include <memory>
#include <string>

namespace webfront::test {

class RestartableServer {
public:
    RestartableServer();
    ~RestartableServer();
    RestartableServer(const RestartableServer&)            = delete;
    RestartableServer& operator=(const RestartableServer&) = delete;

    /// Stops the application if it runs, then starts one on `port` ("0": any) that accepts `origin`; returns its port.
    std::string start(const std::string& port, const std::string& origin);
    void        stop();

private:
    struct Instance;
    std::unique_ptr<Instance> instance;
};

}  // namespace webfront::test
