// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-05
//
// WebFront — tests/unit
// Role: Persistent HTTP connections: several requests per socket, what closes a connection, idle bounds and shutdown.
// Thread: bridge-io | Alloc: unrestricted
// LLM: a real loopback server; the client reads one framed response at a time

#include <webfront/http/HTTPServer.hpp>
#include <webfront/networking/TCPNetworkingStdnet.hpp>
#include <webfront/system/IndexFS.hpp>
#include <webfront/testing/Bdd.hpp>
#include <webfront/tooling/Logger.hpp>

#include <charconv>
#include <chrono>
#include <cstddef>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

using namespace webfront;
using namespace webfront::bdd;
using namespace webfront::http;
using namespace std::chrono_literals;

namespace {

using Net        = networking::TCPStdnet;
using Persisting = Server<Net, fs::IndexFS>;

/// A running server with a route "/echo/" that answers what follows the prefix, and POST bodies.
struct Running {
    explicit Running(KeepAliveOptions options = {}) : server("127.0.0.1", "0") {
        server.setKeepAlive(options);
        route = server.addRoute(
            "/echo/",
            [](const RouteRequest& request) {
                RouteReply reply;
                auto       body     = std::string(request.path.substr(6)) + std::string(request.body);
                reply.contentLength = body.size();
                reply.body          = [body, done = false](std::span<char> out) mutable {
                    if (done)
                        return std::size_t{0};
                    done = true;
                    std::ranges::copy(body, out.begin());
                    return body.size();
                };
                return reply;
            },
            RouteOptions{.postBodyLimit = 64});
        unframed = server.addRoute("/unframed/", [](const RouteRequest&) {
            RouteReply reply;
            reply.body = [done = false](std::span<char> out) mutable {
                if (done)
                    return std::size_t{0};
                done   = true;
                out[0] = 'x';
                return std::size_t{1};
            };
            return reply;
        });
        thread   = std::jthread([this] {
            server.run();
        });
    }
    ~Running() {
        stop();
    }
    void stop() {
        if (!thread.joinable())
            return;
        server.stop();
        thread.join();
        server.drain();
    }

    Persisting               server;
    RouteTable::Registration route, unframed;
    std::jthread             thread;
};

/// A blocking client of one connection.
struct Client {
    explicit Client(const std::string& port) : socket(context) {
        socket.connect(Net::Resolve("127.0.0.1", port));
    }

    void send(std::string_view text) {
        std::error_code error;
        std::size_t     sent = 0;
        while (sent < text.size() && !error)
            sent += socket.write_some(::stdnet::buffer(text.data() + sent, text.size() - sent), error);
    }

    /// The next response, headers and body as its Content-Length frames it; empty once the server closed.
    std::string response(bool head = false) {
        for (;;) {
            if (const auto end = pending.find("\r\n\r\n"); end != std::string::npos) {
                std::size_t length = 0;
                const auto  field  = pending.find("Content-Length: ");
                const bool  framed = field != std::string::npos && field < end;
                if (framed)
                    std::from_chars(pending.data() + field + 16, pending.data() + end, length);
                const auto size = end + 4 + (head ? 0 : length);
                if ((framed || head) && pending.size() >= size) {
                    auto result = pending.substr(0, size);
                    pending.erase(0, size);
                    return result;
                }
            }
            if (!read())
                return std::exchange(pending, {});
        }
    }

    bool closed() {
        return pending.empty() && !read();
    }

private:
    bool read() {
        char            buffer[2048];
        std::error_code error;
        const auto      count = socket.read_some(::stdnet::buffer(buffer, sizeof buffer), error);
        pending.append(buffer, count);
        return count != 0 && !error;
    }

    Net::IoContext context;
    Net::Socket    socket;
    std::string    pending;
};

std::string get(std::string_view target, std::string_view headers = {}, std::string_view version = "1.1") {
    return "GET " + std::string(target) + " HTTP/" + std::string(version) + "\r\nHost: localhost\r\n" + std::string(headers) + "\r\n";
}

bool closing(const std::string& response) {
    return response.find("\r\nConnection: close\r\n") != std::string::npos;
}

}  // namespace

const Scenario persistentRequests{"A connection answers one request after another", [] {
                                      Running running;
                                      Client  client(running.server.port());
                                      then("ten requests on one socket receive ten responses", [&] {
                                          for (int index = 0; index < 10; ++index) {
                                              client.send(get("/echo/" + std::to_string(index)));
                                              const auto response = client.response();
                                              require(response.starts_with("HTTP/1.1 200 OK\r\n"));
                                              require(response.ends_with("\r\n\r\n" + std::to_string(index)));
                                              require(!closing(response));
                                          }
                                      });
                                      then("files, HEAD requests and consumed POST bodies keep it too", [&] {
                                          client.send(get("/WebFront.js", "Accept-Encoding: gzip\r\n"));
                                          require(!closing(client.response()));
                                          client.send("HEAD /echo/x HTTP/1.1\r\nHost: localhost\r\n\r\n");
                                          require(!closing(client.response(true)));
                                          client.send("POST /echo/p HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\n\r\nabc");
                                          const auto posted = client.response();
                                          require(posted.ends_with("pabc"));
                                          require(!closing(posted));
                                          client.send(get("/echo/last"));
                                          require(client.response().ends_with("last"));
                                      });
                                  }};

const Scenario closingRequests{"What does not frame another request closes the connection", [] {
                                   Running    running;
                                   const auto lastOn = [&](std::string_view request) {
                                       Client client(running.server.port());
                                       client.send(request);
                                       const auto response = client.response();
                                       require(!response.empty());
                                       require(client.closed());
                                       return response;
                                   };
                                   then("a client that asks for it", [&] {
                                       require(closing(lastOn(get("/echo/a", "Connection: close\r\n"))));
                                   });
                                   then("HTTP/1.0", [&] {
                                       require(closing(lastOn(get("/echo/a", "", "1.0"))));
                                   });
                                   then("an error", [&] {
                                       require(closing(lastOn(get("/missing"))));
                                       require(closing(lastOn("BROKEN\x01 / HTTP/1.1\r\n\r\n")));
                                   });
                                   then("a body the server does not read", [&] {
                                       require(closing(lastOn(get("/echo/a", "Content-Length: 3\r\n") + "abc")));
                                       require(closing(lastOn(get("/echo/a", "Transfer-Encoding: chunked\r\n"))));
                                   });
                                   then("a second request sent before the first answer is not answered", [&] {
                                       const auto response = lastOn(get("/echo/first") + get("/echo/second"));
                                       require(response.ends_with("first"));
                                       require(closing(response));
                                   });
                                   then("a response without a known length", [&] {
                                       Client client(running.server.port());
                                       client.send(get("/unframed/a"));
                                       const auto response = client.response();
                                       require(closing(response));
                                       require(response.ends_with("x"));
                                   });
                               }};

const Scenario keepAliveBounds{"Persistent connections are bounded", [] {
                                   then("a connection answers at most maxRequests", [] {
                                       Running running({.maxRequests = 2});
                                       Client  client(running.server.port());
                                       client.send(get("/echo/1"));
                                       require(!closing(client.response()));
                                       client.send(get("/echo/2"));
                                       require(closing(client.response()));
                                       require(client.closed());
                                   });
                                   then("a zero idle timeout closes after every response", [] {
                                       Running running({.idleTimeout = 0ms});
                                       Client  client(running.server.port());
                                       client.send(get("/echo/1"));
                                       require(closing(client.response()));
                                   });
                                   then("an idle connection, or a partial second request, expires", [] {
                                       Running running({.idleTimeout = 100ms});
                                       Client  idle(running.server.port()), partial(running.server.port());
                                       idle.send(get("/echo/1"));
                                       require(!closing(idle.response()));
                                       partial.send(get("/echo/1"));
                                       require(!closing(partial.response()));
                                       partial.send("GET /echo/2 HT");
                                       require(idle.closed());
                                       require(partial.closed());
                                   });
                                   then("beyond maxIdleConnections a response closes its connection", [] {
                                       Running running({.maxIdleConnections = 1});
                                       Client  first(running.server.port());
                                       first.send(get("/echo/1"));
                                       require(!closing(first.response()));
                                       Client second(running.server.port());
                                       second.send(get("/echo/2"));
                                       require(closing(second.response()));
                                       first.send(get("/echo/3"));
                                       require(first.response().ends_with("3"));
                                   });
                               }};

const Scenario keepAliveShutdown{"An idle connection does not hold the shutdown", [] {
                                     Running running({.idleTimeout = 1h});
                                     Client  client(running.server.port());
                                     client.send(get("/echo/1"));
                                     require(!closing(client.response()));
                                     const auto start = std::chrono::steady_clock::now();
                                     running.stop();
                                     require(std::chrono::steady_clock::now() - start < 10s);
                                     require(client.closed());
                                 }};

const Scenario persistenceRule{"A request allows persistence only when its framing is complete", [] {
                                   const auto allows = [](std::string_view text, bool consumed = false) {
                                       Request request;
                                       request.consume(text.begin(), text.end());
                                       require(request.completed());
                                       return allowsPersistence(request, consumed);
                                   };
                                   require(allows("GET / HTTP/1.1\r\n\r\n"));
                                   require(allows("GET / HTTP/1.1\r\nContent-Length: 0\r\n\r\n"));
                                   require(!allows("GET / HTTP/1.1\r\nContent-Length: 4\r\n\r\n"));
                                   require(allows("POST / HTTP/1.1\r\nContent-Length: 4\r\n\r\n", true));
                                   require(!allows("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", true));
                                   require(!allows("GET / HTTP/1.0\r\n\r\n"));
                                   require(!allows("GET / HTTP/2.0\r\n\r\n"));
                                   require(!allows("GET / HTTP/1.1\r\nconnection: Close\r\n\r\n"));
                               }};

const Scenario noStaleSpace{"An upgrade on a reused connection takes the space of its own request only", [] {
                                std::promise<std::string> upgraded;
                                auto                      path = upgraded.get_future();
                                Persisting                server("127.0.0.1", "0");
                                server.mount("/s/", [](std::string_view) {
                                    return MountAnswer{};
                                });
                                server.onUpgrade([&upgraded](Net::Socket&&, const UpgradeSpace& space) {
                                    upgraded.set_value(space.path);
                                });
                                std::jthread thread([&] {
                                    server.run();
                                });
                                struct Stop {
                                    Persisting&   server;
                                    std::jthread& thread;
                                    ~Stop() {
                                        server.stop();
                                        thread.join();
                                        server.drain();
                                    }
                                } stop{server, thread};
                                Client client(server.port());
                                client.send(get("/s/abc/WebFront.js", "Accept-Encoding: gzip\r\n"));
                                require(!closing(client.response()));
                                client.send("GET / HTTP/1.1\r\nHost: 127.0.0.1:" + server.port() + "\r\nOrigin: http://127.0.0.1:" + server.port()
                                            + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n");
                                require(path.wait_for(10s) == std::future_status::ready);
                                requireEqual(path.get(), std::string{});
                            }};

const Scenario promisedBody{"A length announced without a body closes the connection", [] {
                                Running running;
                                auto    route = running.server.addRoute("/promise/", [](const RouteRequest&) {
                                    RouteReply reply;
                                    reply.contentLength = 5;
                                    return reply;
                                });
                                Client  client(running.server.port());
                                client.send(get("/promise/a"));
                                const auto response = client.response();
                                require(closing(response));
                                require(client.closed());
                            }};
