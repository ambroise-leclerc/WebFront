// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-05
//
// WebFront — http
// Role: The bounds of persistent HTTP/1.1 connections and the rule deciding whether a request allows one (ADR-005).
// Thread: worker-safe | Alloc: unrestricted
// LLM: security sensitive; a request whose body the server does not read must never leave its connection open

#pragma once

#include <chrono>
#include <cstddef>

namespace webfront::http {

/// The bounds of persistent connections (HTTP/1.1 keep-alive). A connection answers one request at a time: there is no
/// pipelining, a client that sends a second request before the first answer is answered once and closed.
struct KeepAliveOptions {
    /// How long a connection waits for its next request, whole headers included; zero closes after every response.
    std::chrono::milliseconds idleTimeout{5000};
    /// The most requests one connection answers; 1 closes after every response.
    std::size_t maxRequests = 100;
    /// The most connections of a server waiting for their next request; beyond it the response closes its connection.
    std::size_t maxIdleConnections = 64;
};

/// Whether the framing of a request lets its connection carry another one: HTTP/1.1 without `Connection: close`, and no
/// body left unread. `bodyConsumed` says the server read the whole body the request announced with its Content-Length.
template <typename Request>
[[nodiscard]] bool allowsPersistence(const Request& request, bool bodyConsumed = false) {
    if (request.httpVersionMajor != 1 || request.httpVersionMinor < 1 || request.headersContain("Connection", "close"))
        return false;
    // A body is announced by either field. A chunked one is never read; a length other than zero only on a POST route.
    if (!request.getHeadersValues("Transfer-Encoding").empty())
        return false;
    const auto lengths = request.getHeadersValues("Content-Length");
    if (lengths.empty() || bodyConsumed)
        return true;
    for (const auto& length : lengths)
        if (length != "0")
            return false;
    return true;
}

}  // namespace webfront::http
