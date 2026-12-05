// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2022-01-16
//
// WebFront — http
// Role: Minimal HTTP server with WebSocket upgrade: connection coroutines awaiting the senders of a network provider.
// Thread: bridge-io | Alloc: unrestricted
// LLM: core transport; connections are coroutines on the io_context thread, owned by a counting_scope

#pragma once
#include "../ApplicationOrigin.hpp"
#include "../ContentPolicy.hpp"
#include "../networking/BasicNetworking.hpp"
#include "../networking/Tasks.hpp"
#include "../system/FileSystem.hpp"
#include "../system/WindowsCompat.hpp"
#include "../Task.hpp"
#include "../tooling/HexDump.hpp"
#include "AcceptEncoding.hpp"
#include "BlockingWorker.hpp"
#include "BuffersPolicy.hpp"
#include "Encodings.hpp"
#include "GzipCache.hpp"
#include "GzipExecutor.hpp"
#include "KeepAlive.hpp"
#include "MimeType.hpp"
#include "Ranges.hpp"
#include "WebSocket.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <list>
#include <locale>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <regex>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace webfront::tls {
class Credentials;
}

namespace webfront::http {

class Headers {
    struct Header {
        Header() = default;
        Header(std::string_view n, std::string_view v) : name(std::move(n)), value(std::move(v)) { }
        std::string name;
        std::string value;
    };

public:
    /// @return the header value with headerName name (or at least the first one)
    [[nodiscard]] std::optional<std::string> getHeaderValue(std::string_view headerName) const {
        for (auto& header : headers)
            if (caseInsensitiveEqual(header.name, headerName))
                return header.value;
        return {};
    }

    /// @return the list of headers values with the same headerName name
    [[nodiscard]] std::list<std::string> getHeadersValues(std::string_view headerName) const {
        std::list<std::string> values{};
        for (auto& header : headers)
            if (caseInsensitiveEqual(header.name, headerName))
                values.push_back(header.value);
        return values;
    }

    /// @return true if text is contained in the value field of headerName (case insensitive)
    [[nodiscard]] bool headersContain(std::string_view headerName, std::string_view text) const {
        for (auto header : getHeadersValues(headerName)) {
            if (std::search(header.cbegin(),
                            header.cend(),
                            text.cbegin(),
                            text.cend(),
                            [](char c1, char c2) {
                                return (c1 == c2 || std::toupper(c1) == std::toupper(c2));
                            })
                != header.cend())
                return true;
        }
        return false;
    }

    std::vector<Header> headers;

    /** @brief Matches encoding tokens and q=0 exclusions across all Accept-Encoding fields. */
    [[nodiscard]] bool acceptsEncoding(std::string_view coding) const {
        encoding::Preferences preferences(coding);
        for (const auto& field : getHeadersValues("Accept-Encoding"))
            preferences.add(field);
        return preferences.accepted();
    }

private:
    [[nodiscard]] static constexpr bool caseInsensitiveEqual(std::string_view s1, std::string_view s2) {
        return ((s1.size() == s2.size()) && std::equal(s1.begin(), s1.end(), s2.begin(), [](char c1, char c2) {
                    return (c1 == c2 || std::toupper(static_cast<unsigned char>(c1)) == std::toupper(static_cast<unsigned char>(c2)));
                }));
    }
};

struct BadRequestException : public std::runtime_error {
    BadRequestException() : std::runtime_error("Bad HTTP request") { }
};

struct Request : Headers {
    enum class Method { Connect, Delete, Get, Head, Options, Patch, Post, Put, Trace, Undefined };
    Method      method;
    std::string uri;
    int         httpVersionMajor;
    int         httpVersionMinor;

    void reset() {
        headers.clear();
        uri.clear();
    }

    [[nodiscard]] static Method getMethodFromString(std::string_view text) {
        for (size_t index = 0; index < methodNames.size(); ++index)
            if (methodNames[index] == text)
                return static_cast<Method>(index);
        return Method::Undefined;
    }

    [[nodiscard]] std::string_view getMethodName() const {
        return method == Method::Undefined ? "Undefined" : methodNames[static_cast<size_t>(method)];
    }

    void setMethod(std::string_view text) {
        method = getMethodFromString(text);
    }

    [[nodiscard]] bool isUpgradeRequest(std::string_view protocol) const {
        return headersContain("Connection", "upgrade") && headersContain("Upgrade", protocol);
    }

    template <typename InputIterator>
    bool parseSomeData(InputIterator begin, InputIterator end) {
        while (begin != end)
            if (completeRequest(*begin++))
                return true;

        return false;
    }

    /// Parses up to the end of the headers and returns where it stopped: the bytes after it start the body.
    template <typename InputIterator>
    InputIterator consume(InputIterator begin, InputIterator end) {
        while (begin != end && !completed())
            completeRequest(*begin++);
        return begin;
    }

    bool completed() const {
        return state == State::completed;
    }

private:
    std::string methodBuffer;

    /** @brief Accumulates a validated HTTP version digit without signed overflow. */
    static void appendVersionDigit(int& version, char digit) {
        const auto value = digit - '0';
        if (version > (std::numeric_limits<int>::max() - value) / 10)
            throw BadRequestException();
        version = version * 10 + value;
    }

    // clang-format off
    enum class State { methodStart, method, URI, versionH, versionT1, versionT2, versionP, versionSlash, versionMajorStart, versionMajor, versionMinorStart,
                 versionMinor, newline1, headerLineStart, headerLws, headerName, spaceBeforeHeaderValue, headerValue, newline2, newline3, completed };
    State state { State::methodStart };    
    bool completeRequest(char input) {
        auto isChar = [](char c) { return static_cast<unsigned char>(c) <= 127; };
        auto isCtrl = [](char c) { return static_cast<unsigned char>(c) <= 31 || c == 127; };
        auto isSpecial = [](char c) {   switch (c) {
            case '(': case ')': case '<': case '>': case '@': case ',': case ';': case ':': case '\\': case '"':
            case '/': case '[': case ']': case '?': case '=': case '{': case '}': case ' ': case '\t': return true;
            default: return false;
        }};
        auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
        auto setState = [this](bool cond, State next) {
            state = next;
            if (cond) throw BadRequestException();
        };

        using enum State;
        switch (state) {
            case methodStart:
                setState(!isChar(input) || isCtrl(input) || isSpecial(input), method);
                methodBuffer = input;
                break;
            case method: if (input == ' ') { state = URI; setMethod(methodBuffer); }
                              else if (!isChar(input) || isCtrl(input) || isSpecial(input)) { throw BadRequestException(); }
                              else methodBuffer.push_back(input);
                break;
            case URI: if (input == ' ') { state = versionH; break; }
                           else if (isCtrl(input)) throw BadRequestException();
                           else { uri.push_back(input); break; }
            case versionH: setState(input != 'H', versionT1); break;
            case versionT1: setState(input != 'T', versionT2); break;
            case versionT2: setState(input != 'T', versionP); break;
            case versionP: setState(input != 'P', versionSlash); break;
            case versionSlash: setState(input != '/', versionMajorStart); httpVersionMajor = 0; httpVersionMinor = 0; break;
            case versionMajorStart: setState(!isDigit(input), versionMajor); appendVersionDigit(httpVersionMajor, input); break;
            case versionMajor: if (input == '.') state = versionMinorStart;
                                    else if (isDigit(input)) appendVersionDigit(httpVersionMajor, input);
                                    else throw BadRequestException();
                break;
            case versionMinorStart: setState(!isDigit(input), versionMinor); appendVersionDigit(httpVersionMinor, input); break;
            case versionMinor: if (input == '\r') state = newline1;
                                    else if (isDigit(input)) appendVersionDigit(httpVersionMinor, input);
                                    else throw BadRequestException();
                break;
            case newline1: setState(input != '\n', headerLineStart); break;
            case headerLineStart: if (input == '\r') { state = newline3; break; }
                                       else if (!headers.empty() && (input == ' ' || input == '\t')) { state = headerLws; break; }
                                       else if (!isChar(input) || isCtrl(input) || isSpecial(input)) throw BadRequestException();
                                       else { headers.push_back({}); headers.back().name.push_back(input); state = headerName; break; }
            case headerLws:if (input == '\r') { state = newline2; break; }
                                 else if (input == ' ' || input == '\t') break;
                                 else if (isCtrl(input)) throw BadRequestException();
                                 else { state = headerValue; headers.back().value.push_back(' '); headers.back().value.push_back(input); break; }  // an obsolete line fold becomes one space (RFC 9112 §5.2), not a concatenation
            case headerName: if (input == ':') { state = spaceBeforeHeaderValue; break; }
                                  else if (!isChar(input) || isCtrl(input) || isSpecial(input)) throw BadRequestException();
                                  else { headers.back().name.push_back(input); break; }
            case spaceBeforeHeaderValue: if (input == ' ' || input == '\t') break;
                                             else if (input == '\r') { state = newline2; break; }
                                             else if (isCtrl(input)) throw BadRequestException();
                                             else { headers.back().value.push_back(input); state = headerValue; break; }
            case headerValue: if (input == '\r') { state = newline2; break; }
                                   else if (isCtrl(input) && input != '\t') throw BadRequestException();
                                   else { headers.back().value.push_back(input); break; }
            case newline2: setState(input != '\n', headerLineStart); break;
            case newline3: if (input == '\n') { state = completed; return true; } else throw BadRequestException();
            case completed: return true;
            default: throw BadRequestException();
        }
        return false;
    }
    inline static std::array methodNames{"CONNECT", "DELETE", "GET", "HEAD", "OPTIONS", "PATCH", "POST", "PUT", "TRACE"};
};  // clang-format on

struct Response : Headers {
    enum StatusCode : uint16_t {
        continue_             = 100,
        switchingProtocols    = 101,
        ok                    = 200,
        accepted              = 202,
        partialContent        = 206,
        movedPermanently      = 301,
        found                 = 302,
        seeOther              = 303,
        temporaryRedirect     = 307,
        permanentRedirect     = 308,
        badRequest            = 400,
        unauthorized          = 401,
        forbidden             = 403,
        notFound              = 404,
        methodNotAllowed      = 405,
        notAcceptable         = 406,
        lengthRequired        = 411,
        payloadTooLarge       = 413,
        rangeNotSatisfiable   = 416,
        internalServerError   = 500,
        notImplemented        = 501,
        serviceUnavailable    = 503,
        variantAlsoNegotiates = 506
    };
    StatusCode  statusCode;
    std::string content;
    /// Set by the server when the connection stays open after this response.
    bool keepAlive = false;

    static Response getStatusResponse(StatusCode code) {
        Response response;
        response.statusCode = code;
        response.content    = "<html><head><title>" + toString(code) + "</title></head>";
        response.content   += "<body><h1>" + std::to_string(code) + " " + toString(code) + "</h1></body></html>";
        response.headers.emplace_back("Content-Length", std::to_string(response.content.size()));
        response.headers.emplace_back("Content-Type", "text/html");

        return response;
    }

    template <typename Net>
    [[nodiscard]] std::vector<typename Net::ConstBuffer> toBuffers() const {
        std::vector<typename Net::ConstBuffer> buffers;
        httpStatus = "HTTP/1.1 " + std::to_string(statusCode) + " " + toString(statusCode) + "\r\n";
        buffers.push_back(Net::Buffer(httpStatus));

        static const char separator[] = {':', ' '};
        static const char crlf[]      = {'\r', '\n'};
        for (auto& header : headers) {
            buffers.push_back(Net::Buffer(header.name));
            buffers.push_back(Net::Buffer(separator));
            buffers.push_back(Net::Buffer(header.value));
            buffers.push_back(Net::Buffer(crlf));
        }
        // Announced before the socket is shut down, so that a browser does not reuse it; HTTP/1.1 connections persist
        // otherwise, and upgraded WebSockets remain open.
        if (statusCode != switchingProtocols && !keepAlive)
            buffers.push_back(Net::Buffer(std::string_view{"Connection: close\r\n"}));
        buffers.push_back(Net::Buffer(crlf));
        if (!content.empty())
            buffers.push_back(Net::Buffer(content));

        return buffers;
    }

private:
    // Buffer views must stay valid independently until this response's asynchronous send ends.
    mutable std::string httpStatus;

    [[nodiscard]] static std::string toString(StatusCode code) {
        static constexpr std::array<std::pair<StatusCode, std::string_view>, 23> names{
            {{continue_, "Continue"},
             {switchingProtocols, "Switching Protocols"},
             {ok, "OK"},
             {accepted, "Accepted"},
             {partialContent, "Partial Content"},
             {movedPermanently, "Moved Permanently"},
             {found, "Found"},
             {seeOther, "See Other"},
             {temporaryRedirect, "Temporary Redirect"},
             {permanentRedirect, "Permanent Redirect"},
             {badRequest, "Bad Request"},
             {unauthorized, "Unauthorized"},
             {forbidden, "Forbidden"},
             {notFound, "Not Found"},
             {methodNotAllowed, "Method Not Allowed"},
             {notAcceptable, "Not Acceptable"},
             {lengthRequired, "Length Required"},
             {payloadTooLarge, "Payload Too Large"},
             {rangeNotSatisfiable, "Range Not Satisfiable"},
             {internalServerError, "Internal Server Error"},
             {notImplemented, "Not Implemented"},
             {serviceUnavailable, "Service Unavailable"},
             {variantAlsoNegotiates, "Variant Also Negotiates"}}
        };
        for (const auto& [status, name] : names)
            if (status == code)
                return std::string(name);
        return {};
    }
};

/// The request a dynamic route answers: the parsed request, its decoded path and its raw query.
struct RouteRequest {
    const Request&   request;
    std::string_view path;    ///< Percent-decoded, without the query; always starts with the route's prefix.
    std::string_view query;   ///< After the '?', undecoded; empty when there is none.
    std::string_view body{};  ///< The body of a `POST` (see RouteOptions::postBodyLimit); empty for `GET` and `HEAD`.
};

/// What a route handler produces. The server adds `Content-Length` (from `contentLength`) and `Connection`;
/// a handler sets the others (`Content-Type`, `Content-Range`, `Content-Disposition`, `Cache-Control`...).
struct RouteReply {
    Response::StatusCode                             status = Response::ok;
    std::vector<std::pair<std::string, std::string>> headers;
    /// Exact size of the body. Unset with a body: the body ends when the connection closes.
    std::optional<std::uint64_t> contentLength;
    /// Fills the buffer with the next bytes of the body and returns their count; 0 ends the body. Called on
    /// the server's worker thread, one chunk at a time, so memory use does not depend on the body's size.
    /// Never called for `HEAD`. A throw ends the response by closing the connection.
    std::function<std::size_t(std::span<char>)> body;
};

/// Answers `GET` and `HEAD` requests under a prefix, and `POST` when the route accepts it. Runs on the server's
/// worker thread, not on the I/O context: it may block (disk, remote storage) without delaying other connections. A
/// throw answers 500.
using RouteHandler = std::function<RouteReply(const RouteRequest&)>;

/// How a route is served beyond its prefix and handler.
struct RouteOptions {
    /// The path after the prefix carries a secret (a read token): the server never writes it to its logs.
    bool secretPath = false;
    /// Applied to the answers the server generates for this route (4xx, 500), which never pass through the handler.
    std::function<void(RouteReply&)> harden{};
    /// Set, the route also answers `POST` with a body of at most this many bytes, announced by `Content-Length` and
    /// read whole before the handler runs. A request without `Content-Length` is refused with 411, one with a
    /// `Transfer-Encoding` with 501 (no chunked bodies), a malformed length with 400, a longer body with 413; a
    /// connection that ends before the announced length is closed without calling the handler. `Expect: 100-continue`
    /// is answered with `100 Continue` before the body is read.
    std::optional<std::size_t> postBodyLimit{};
};

/// The dynamic routes of a server. Prefixes never overlap, so at most one route matches a path. The root route
/// (addRoot) answers the path "/" alone, not the paths under it.
class RouteTable {
public:
    struct Entry {
        std::string  prefix;
        RouteHandler handler;
        /// The path after the prefix carries a secret (a read token): the server never writes it to its logs.
        bool secretPath = false;
        /// Applied to the answers the server generates for this route (4xx, 500), which never pass through the handler.
        std::function<void(RouteReply&)> harden;
        /// See RouteOptions::postBodyLimit: unset, the route refuses `POST` with 405.
        std::optional<std::size_t> postBodyLimit;
        /// The route answers its prefix alone ("/" for the root route), not the paths under it.
        bool exact = false;
    };

private:
    struct State {
        std::mutex                          mutex;
        std::vector<std::shared_ptr<Entry>> entries;
    };

public:
    /// Removes its route when destroyed or reset, and stays safe after the table is gone. A request already
    /// running keeps the handler it started with; no later request reaches it.
    class Registration {
    public:
        Registration()                               = default;
        Registration(const Registration&)            = delete;
        Registration& operator=(const Registration&) = delete;
        Registration(Registration&& other) noexcept : state(std::move(other.state)), entry(std::move(other.entry)) { }
        Registration& operator=(Registration&& other) noexcept {
            if (this != &other) {
                reset();
                state = std::move(other.state);
                entry = std::move(other.entry);
            }
            return *this;
        }
        ~Registration() {
            reset();
        }

        void reset() noexcept {
            if (auto owner = state.lock()) {
                std::lock_guard lock(owner->mutex);
                std::erase(owner->entries, entry);
            }
            state.reset();
            entry.reset();
        }
        [[nodiscard]] explicit operator bool() const noexcept {
            return !state.expired();
        }

    private:
        friend class RouteTable;
        Registration(std::weak_ptr<State> owner, std::shared_ptr<Entry> route) : state(std::move(owner)), entry(std::move(route)) { }
        std::weak_ptr<State>   state;
        std::shared_ptr<Entry> entry;
    };

    /// @param prefix absolute path ending with '/', such as "/webfront/services/files/"; "/" is refused, as is
    ///        anything that would cover the protected "/WebFront.js" (ADR-002).
    /// @throws std::invalid_argument for a malformed prefix, an empty handler, or a prefix that contains
    ///         or is contained in a registered one.
    [[nodiscard]] Registration add(std::string prefix, RouteHandler handler, bool secretPath = false, std::function<void(RouteReply&)> harden = {}) {
        return add(std::move(prefix), std::move(handler), RouteOptions{.secretPath = secretPath, .harden = std::move(harden), .postBodyLimit = {}});
    }

    /// The same, with the options of RouteOptions (`POST` accepted with a bounded body...).
    [[nodiscard]] Registration add(std::string prefix, RouteHandler handler, RouteOptions options) {
        if (!handler)
            throw std::invalid_argument("A route needs a handler");
        if (!validPrefix(prefix))
            throw std::invalid_argument("Invalid route prefix '" + prefix + "'");
        // The log redaction recognizes the services space only: a secret route elsewhere could not be masked reliably.
        if (options.secretPath && !prefix.starts_with("/webfront/services/"))
            throw std::invalid_argument("A secret route must live under /webfront/services/, not '" + prefix + "'");
        return insert(
            std::make_shared<Entry>(Entry{std::move(prefix), std::move(handler), options.secretPath, std::move(options.harden), options.postBodyLimit, false}));
    }

    /// Registers the root route: it answers the path "/" alone (with any query), every other path keeps its route or
    /// goes to the file providers. Only RouteOptions::secretPath is refused, since a secret route lives under
    /// /webfront/services/.
    /// @throws std::invalid_argument for an empty handler, a secret path, or a root route already registered.
    [[nodiscard]] Registration addRoot(RouteHandler handler, RouteOptions options = {}) {
        if (!handler)
            throw std::invalid_argument("A route needs a handler");
        if (options.secretPath)
            throw std::invalid_argument("A secret route must live under /webfront/services/, not '/'");
        return insert(std::make_shared<Entry>(Entry{"/", std::move(handler), false, std::move(options.harden), options.postBodyLimit, true}));
    }

    /// @return the route whose prefix starts the path, or the root route for "/" (and unless `withRoot` is false), kept
    ///         alive for as long as the caller holds it.
    [[nodiscard]] std::shared_ptr<const Entry> find(std::string_view path, bool withRoot = true) const {
        std::lock_guard lock(state->mutex);
        for (const auto& entry : state->entries)
            if (entry->exact ? withRoot && path == entry->prefix : path.starts_with(entry->prefix))
                return entry;
        return {};
    }

    /// True for an absolute path ending with '/', other than "/" (see addRoot), without "..", "//", "/./", control or
    /// reserved characters.
    [[nodiscard]] static bool validPrefix(std::string_view prefix) {
        if (prefix.size() < 2 || !prefix.starts_with('/') || !prefix.ends_with('/'))
            return false;
        if (prefix.find("..") != std::string_view::npos || prefix.find("//") != std::string_view::npos || prefix.find("/./") != std::string_view::npos)
            return false;
        return std::none_of(prefix.begin(), prefix.end(), [](char c) {
            return static_cast<unsigned char>(c) <= 32 || c == 127 || c == '?' || c == '#' || c == '%' || c == '\\';
        });
    }

private:
    // A prefix route covers the paths that start with its prefix, an exact one only its own: two routes collide when one
    // would answer a path of the other.
    Registration insert(std::shared_ptr<Entry> entry) {
        const auto covers = [](const Entry& route, const Entry& other) {
            return route.exact ? other.exact && other.prefix == route.prefix : other.prefix.starts_with(route.prefix);
        };
        std::lock_guard lock(state->mutex);
        for (const auto& other : state->entries)
            if (covers(*entry, *other) || covers(*other, *entry))
                throw std::invalid_argument("Route prefix '" + entry->prefix + "' collides with '" + other->prefix + "'");
        state->entries.push_back(entry);
        return {state, std::move(entry)};
    }

    std::shared_ptr<State> state = std::make_shared<State>();
};

/// What the resolver of a mount answers for a segment (see Server::mount).
struct MountAnswer {
    /// The routes of the space that the segment names, consulted before the server's own; null when it has none.
    std::shared_ptr<const RouteTable> routes{};
    /// Set, the request is answered with this reply, and nothing of the space is served (unknown space, full server...).
    std::optional<RouteReply> refusal{};
    /// What the resolver resolved, handed unchanged to the upgrade handler of a WebSocket of this request (UpgradeSpace):
    /// the connection then joins that very space, not whichever has the segment once the upgrade completes.
    std::shared_ptr<void> target{};
};

/// Where a connection upgraded to a WebSocket belongs: the space its mount resolved for the upgrade request (empty outside
/// the mounts) and the path of the request, which WebFront.js makes the directory of its page.
struct UpgradeSpace {
    std::string           path;    ///< The path of the mount and segment, "/s/abc/"; empty outside the mounts.
    std::shared_ptr<void> target;  ///< MountAnswer::target.
    /// The path of the upgrade request, within the space under a mount: decoded and normalized as a file request reads it
    /// (empty and "." segments dropped, a trailing slash kept), without the query. "/a/b/" for `ws://host/a/b/`, "/sub/"
    /// for `ws://host/s/abc/sub/` under the mount "/s/".
    std::string requestPath;
};

/// Called on the server context with the decoded segment that follows the prefix of a mount: `/s/abc/x` gives "abc".
using MountResolver = std::function<MountAnswer(std::string_view segment)>;

/// A reply with a short text body, for a refusal for instance.
[[nodiscard]] inline RouteReply textReply(Response::StatusCode status, std::string text, std::string contentType = "text/plain; charset=utf-8") {
    RouteReply reply;
    reply.status = status;
    reply.headers.emplace_back("Content-Type", std::move(contentType));
    reply.contentLength = text.size();
    reply.body          = [text = std::move(text), sent = std::size_t{0}](std::span<char> out) mutable {
        const auto count = std::min(out.size(), text.size() - sent);
        std::copy_n(text.data() + sent, count, out.data());
        sent += count;
        return count;
    };
    return reply;
}

/// A redirection to `location`, with an empty body: `301` and `308` are permanent, which browsers may cache; `302`, `303`
/// and `307` are temporary and carry `Cache-Control: no-store`, so that a later visit asks again (a lobby that hands out a
/// new session answers `303 See Other`). `307` and `308` keep the method and body of the request, `303` turns them into a
/// `GET`. Throws std::invalid_argument for a status that is not a redirection, or a location that is empty or holds a
/// control character, which would split the header.
[[nodiscard]] inline RouteReply redirectReply(Response::StatusCode status, std::string location) {
    switch (status) {
        case Response::movedPermanently:
        case Response::found:
        case Response::seeOther:
        case Response::temporaryRedirect:
        case Response::permanentRedirect:
            break;
        default:
            throw std::invalid_argument("redirectReply takes a redirection status (301, 302, 303, 307 or 308), not " + std::to_string(status));
    }
    if (location.empty() || std::any_of(location.begin(), location.end(), [](char c) {
            return static_cast<unsigned char>(c) < 32 || c == 127;
        }))
        throw std::invalid_argument("redirectReply takes a non-empty location without control characters");
    RouteReply reply;
    reply.status = status;
    reply.headers.emplace_back("Location", std::move(location));
    if (status != Response::movedPermanently && status != Response::permanentRedirect)
        reply.headers.emplace_back("Cache-Control", "no-store");
    reply.contentLength = 0;
    reply.body          = [](std::span<char>) {
        return std::size_t{0};
    };
    return reply;
}

namespace routing {

/// True when a request target may carry a read token (it names the services space): its text is then never logged,
/// whether or not the target qualifies for route dispatch (a rejected target, an upgrade request...). The target is
/// judged as the server and the file providers would read it: percent-decoded (twice, for a doubly encoded one),
/// with backslashes as separators and empty or "." segments dropped, in any letter case.
inline bool mentionsServices(std::string_view target) {
    constexpr std::string_view marker = "webfront/services";
    std::string                text(target.substr(0, target.find('?')));
    for (int pass = 0; pass < 3; ++pass) {
        std::string lowered;
        lowered.reserve(text.size());
        for (const char c : text)
            lowered += c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::string normalized;
        for (std::size_t from = 0; from <= lowered.size();) {
            const auto end     = std::min(lowered.find('/', from), lowered.size());
            const auto segment = std::string_view(lowered).substr(from, end - from);
            if (!segment.empty() && segment != ".")
                normalized += (normalized.empty() ? "" : "/") + std::string(segment);
            from = end + 1;
        }
        if (normalized.find(marker) != std::string::npos)
            return true;
        auto decoded = uri::decode(lowered, false);
        if (decoded == lowered)
            return false;
        text = std::move(decoded);
    }
    return true;  // still encoded after three layers: nothing is worth showing
}

/// The prefixes followed by a secret segment (Server::addSecretPrefix): a capability such as a session's identifier in
/// "/s/<id>/index.html". What the logs show of a path covered by one of them has that segment masked: "/s/*/index.html".
/// Thread-safe; prefixes are only added.
class SecretPrefixes {
public:
    /// @param prefix absolute path ending with '/' (RouteTable::validPrefix is the caller's check).
    void add(std::string_view prefix) {
        auto             segments = segmentsOf(prefix);
        std::scoped_lock lock{mutex};
        if (std::ranges::find(prefixes, segments) == prefixes.end())
            prefixes.push_back(std::move(segments));
    }

    /// The path (its query cut) as the logs may show it when a secret prefix covers it, otherwise nothing. The path is
    /// judged as the server and the file providers would read it: percent-decoded (up to three times), with backslashes
    /// as separators, empty or "." segments dropped, in any letter case; the segment that follows each covering prefix is
    /// replaced by '*', in every layer of encoding at once. A path still encoded after three layers is masked whole ("/*").
    /// @param mount the prefix of the mount the target is under, if any: its segment is masked too, and the secret prefixes
    ///        also cover the target as the space reads it, from its own root.
    [[nodiscard]] std::optional<std::string> masked(std::string_view target, std::string_view mount = {}) const {
        std::vector<std::vector<std::string>> secret;
        {
            std::scoped_lock lock{mutex};
            if (prefixes.empty() && mount.empty())
                return {};  // an application without secret prefixes pays nothing more per request
            secret = prefixes;
        }
        if (!mount.empty()) {
            const auto space = segmentsOf(mount);
            for (std::size_t index = 0, count = secret.size(); index < count; ++index) {
                auto within = space;
                within.emplace_back();  // the segment of the space, whatever it is
                within.insert(within.end(), secret[index].begin(), secret[index].end());
                secret.push_back(std::move(within));
            }
            secret.push_back(space);
        }
        // An empty segment of a prefix stands for any segment (never one of a path, where empty segments are dropped).
        const auto sameText = [](std::string_view a, std::string_view b) {
            return a.empty() || std::ranges::equal(a, b, [](char x, char y) {
                       return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
                   });
        };
        const auto split = [](std::string_view text) {
            std::vector<std::string_view> segments;
            for (std::size_t from = 0; from <= text.size();) {
                const auto end     = std::min(text.find_first_of("/\\", from), text.size());
                const auto segment = text.substr(from, end - from);
                if (!segment.empty() && segment != ".")
                    segments.push_back(segment);
                from = end + 1;
            }
            return segments;
        };
        // Every layer of encoding is read before anything is shown: a separator decoded in a later layer can put a secret
        // after another prefix ("/s/abc/files%2Ftoken" under "/s/" and "/s/abc/files/").
        std::vector<std::string> layers{std::string(target.substr(0, target.find('?')))};
        for (;;) {
            auto decoded = uri::decode(layers.back(), false);
            if (decoded == layers.back())
                break;
            if (layers.size() == 3)
                return std::string("/*");  // still encoded after three layers: nothing is worth showing
            layers.push_back(std::move(decoded));
        }
        // The last layer is shown. A segment hidden in an earlier layer hides what it decodes to, so that no layer reveals
        // what another one masks ("/s/a%2Fb/" shows neither "a" nor "b").
        const auto&           shownText = layers.back();
        const auto            segments  = split(shownText);
        std::vector<bool>     hidden(segments.size(), false);
        std::set<std::string> hiddenText;
        bool                  covered = false;
        for (const auto& layer : layers) {
            const auto pieces = split(layer);
            const bool last   = &layer == &layers.back();
            for (const auto& prefix : secret) {
                if (pieces.size() <= prefix.size() || !std::ranges::equal(prefix, std::span(pieces).first(prefix.size()), sameText))
                    continue;
                covered = true;
                if (last) {
                    hidden[prefix.size()] = true;
                    continue;
                }
                std::string secretText(pieces[prefix.size()]);
                for (auto decoded = uri::decode(secretText, false); decoded != secretText; decoded = uri::decode(secretText, false))
                    secretText = std::move(decoded);
                for (const auto piece : split(secretText))
                    hiddenText.emplace(piece);
            }
        }
        if (!covered)
            return {};
        std::string shown;
        for (std::size_t index = 0; index < segments.size(); ++index)
            shown += "/" + (hidden[index] || hiddenText.contains(std::string(segments[index])) ? std::string("*") : std::string(segments[index]));
        if (shownText.ends_with('/') || shownText.ends_with('\\'))
            shown += '/';
        return shown;
    }

    /// The path as the logs show it: masked when a secret prefix covers it, otherwise as it is, its query cut (it may quote a URL).
    [[nodiscard]] std::string logged(std::string_view target, std::string_view mount = {}) const {
        if (auto shown = masked(target, mount))
            return std::move(*shown);
        return std::string(target.substr(0, target.find('?')));
    }

private:
    static std::vector<std::string> segmentsOf(std::string_view prefix) {
        std::vector<std::string> segments;
        for (std::size_t from = 1; from < prefix.size();) {
            const auto end = std::min(prefix.find('/', from), prefix.size());
            if (end > from)
                segments.emplace_back(prefix.substr(from, end - from));
            from = end + 1;
        }
        return segments;
    }

    mutable std::mutex                    mutex;
    std::vector<std::vector<std::string>> prefixes;  // the segments of each prefix
};

/// What contentLength returns for a length that is not a decimal number, or for several different lengths.
inline constexpr std::uint64_t malformedLength = std::numeric_limits<std::uint64_t>::max();

/// The fields called `name` (case-insensitive), in order, by reference: no list is built, no value is copied.
inline auto fieldsNamed(const Request& request, std::string_view name) {
    return request.headers | std::views::filter([name](const auto& header) {
               return std::ranges::equal(header.name, name, [](char a, char b) {
                   return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
               });
           });
}

/// The text without the optional whitespace (spaces and tabs) around it (RFC 9110 §5.6.3).
inline std::string_view trimmed(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
        text.remove_suffix(1);
    return text;
}

/// The length announced by `Content-Length`: none without the header, malformedLength for a value that is not a decimal
/// number (or overflows) and for several lengths that disagree (RFC 9112 §6.3). Whitespace around a value is ignored,
/// and a list of equal values, `5, 5` (also what repeated fields amount to), is the one length they all give.
inline std::optional<std::uint64_t> contentLength(const Request& request) {
    std::optional<std::uint64_t> length;
    for (const auto& field : fieldsNamed(request, "Content-Length")) {
        std::string_view rest = field.value;
        for (bool more = true; more;) {
            const auto comma = rest.find(',');
            more             = comma != std::string_view::npos;
            const auto value = trimmed(rest.substr(0, comma));
            if (more)
                rest.remove_prefix(comma + 1);
            std::uint64_t parsed    = 0;
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (value.empty() || error != std::errc{} || end != value.data() + value.size() || parsed == malformedLength)
                return malformedLength;
            if (length && *length != parsed)
                return malformedLength;
            length = parsed;
        }
    }
    return length;
}

/// Whether the field `name` is present, whatever its value.
inline bool hasField(const Request& request, std::string_view name) {
    return !std::ranges::empty(fieldsNamed(request, name));
}

/// Whether the client waits for `100 Continue` before it sends the body: `Expect` lists `100-continue` (RFC 9110 §10.1.1:
/// a comma-separated list, each element a token compared without case, not a substring), from an HTTP/1.1 or later
/// client, as an interim answer is never sent to 1.0.
inline bool expectsContinue(const Request& request) {
    if (request.httpVersionMajor < 1 || (request.httpVersionMajor == 1 && request.httpVersionMinor < 1))
        return false;
    constexpr std::string_view token = "100-continue";
    for (const auto& field : fieldsNamed(request, "Expect")) {
        std::string_view rest = field.value;
        for (bool more = true; more;) {
            const auto comma = rest.find(',');
            more             = comma != std::string_view::npos;
            const auto text  = trimmed(rest.substr(0, comma));
            if (more)
                rest.remove_prefix(comma + 1);
            if (std::ranges::equal(text, token, [](char a, char b) {
                    return std::tolower(static_cast<unsigned char>(a)) == b;
                }))
                return true;
        }
    }
    return false;
}

/// The path without empty and "." segments, so that "/a//b/./c" reaches the route of "/a/b/c" instead of falling
/// through to the file providers, which would resolve it to the same file. A trailing slash is kept.
inline std::string collapseSegments(std::string path) {
#ifdef _WIN32
    std::replace(path.begin(), path.end(), '\\', '/');  // the providers resolve a backslash as a separator there
#endif
    std::string collapsed;
    for (std::size_t start = 0; start < path.size();) {
        const auto end     = path.find('/', start);
        const auto segment = std::string_view(path).substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!segment.empty() && segment != ".") {
            collapsed += '/';
            collapsed += segment;
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    if (collapsed.empty() || path.ends_with('/'))
        collapsed += '/';
    return collapsed;
}

/// The normalized path and raw query of an origin-form request target, or nothing when it is not a safe one.
/// The path is percent-decoded and a literal '+' stays a '+', as in any URL path.
inline std::optional<std::pair<std::string, std::string>> splitTarget(const std::string& uri) {
    const auto mark    = uri.find('?');
    const auto decoded = uri::decode(std::string_view(uri).substr(0, mark), false);
    if (!decoded.starts_with('/') || decoded.find("..") != std::string::npos)
        return {};
    if (std::any_of(decoded.begin(), decoded.end(), [](char c) {
            return static_cast<unsigned char>(c) < 32 || c == 127;
        }))
        return {};
    return std::pair{collapseSegments(decoded), mark == std::string::npos ? std::string{} : uri.substr(mark + 1)};
}

/// The rule of a segment that names something under a mount (an application space): not empty, not ".", without "..",
/// '/', '\\' or a control character. A path whose decoded segment breaks it is never served (splitTarget refuses "..").
[[nodiscard]] inline bool validSegment(std::string_view segment) {
    if (segment.empty() || segment == "." || segment.find("..") != std::string_view::npos)
        return false;
    return std::none_of(segment.begin(), segment.end(), [](char c) {
        return c == '/' || c == '\\' || static_cast<unsigned char>(c) < 32 || c == 127;
    });
}

/// The segments of a path as it came, each percent-decoded on its own, without the empty and "." ones (as collapseSegments
/// drops them) unless `keepAll`: "/s/a%2Fb/./c" gives "s", "a/b" and "c", where decoding the whole path first would give
/// four segments; with `keepAll`, "", "s", "a/b", "." and "c".
inline std::vector<std::string> decodedSegments(std::string_view raw, bool keepAll = false) {
    std::vector<std::string> segments;
    for (std::size_t start = 0; start <= raw.size();) {
#ifdef _WIN32
        const auto end = std::min(raw.find_first_of("/\\", start), raw.size());  // a separator for the providers there
#else
        const auto end = std::min(raw.find('/', start), raw.size());
#endif
        auto decoded = uri::decode(raw.substr(start, end - start), false);
        if (keepAll || (!decoded.empty() && decoded != "."))
            segments.push_back(std::move(decoded));
        start = end + 1;
    }
    return segments;
}

/// Refuses what could split a response or contradict the framing the server owns.
inline void validateReply(const RouteReply& reply) {
    const auto isToken = [](std::string_view name) {
        return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
            // RFC 9110 tchar, spelled out: std::isalnum depends on the locale and may accept non-ASCII bytes.
            return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                   || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
        });
    };
    for (const auto& [name, value] : reply.headers) {
        if (!isToken(name))
            throw std::runtime_error("Invalid response header name '" + name + "'");
        if (std::any_of(value.begin(), value.end(), [](char c) {
                return c == '\r' || c == '\n' || c == '\0';
            }))
            throw std::runtime_error("Invalid value for response header '" + name + "'");
        for (const auto reserved : {std::string_view("Content-Length"), std::string_view("Connection"), std::string_view("Transfer-Encoding")})
            if (std::ranges::equal(name, reserved, [](char a, char b) {
                    return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
                }))
                throw std::runtime_error("Response header '" + name + "' belongs to the server");
    }
}

}  // namespace routing

/// The reply of a route that serves `file` as `contentType`, with the byte ranges of RFC 9110 §14: `Range` selects
/// one part (206 with `Content-Range`, 416 when it starts past the end), `If-Range` conditions it on the file's
/// entity tag, several ranges are answered in full, and only the selected bytes are read, in chunks, by the server.
/// A file that is encoded or has no known size is answered in full with `Accept-Ranges: none`.
/// The handler adds what it alone knows (`Cache-Control`, `Content-Disposition`...).
[[nodiscard]] inline RouteReply fileReply(const Request& request, fs::File file, std::string contentType) {
    RouteReply reply;
    reply.headers.emplace_back("Content-Type", std::move(contentType));
    const auto size = file.knownSize();
    if (file.isEncoded()) {
        // The stored bytes are sent as they are: the client must accept their coding (no decoding here).
        reply.headers.emplace_back("Vary", "Accept-Encoding");
        if (!request.acceptsEncoding(file.getEncoding())) {
            reply.status        = Response::notAcceptable;
            reply.contentLength = 0;
            return reply;
        }
        reply.headers.emplace_back("Content-Encoding", std::string(file.getEncoding()));
    }
    if (file.isEncoded() || !size) {
        reply.headers.emplace_back("Accept-Ranges", "none");
        reply.body = [file = std::make_shared<fs::File>(std::move(file))](std::span<char> out) {
            return file->read(out);
        };
        reply.contentLength = size;
        return reply;
    }
    reply.headers.emplace_back("Accept-Ranges", "bytes");
    if (file.entityTag())
        reply.headers.emplace_back("ETag", *file.entityTag());
    // Range is defined for GET only (RFC 9110 §14.2): HEAD describes the full response.
    const auto selection = request.method == Request::Method::Get ? range::select(request, *size, file.entityTag()) : range::Selection{};
    if (selection.outcome == range::Outcome::unsatisfiable) {
        reply.status = Response::rangeNotSatisfiable;
        reply.headers.emplace_back("Content-Range", range::unsatisfiedContentRange(*size));
        reply.contentLength = 0;
        return reply;
    }
    std::uint64_t first  = 0;
    std::uint64_t length = *size;
    if (selection.outcome == range::Outcome::partial) {
        reply.status = Response::partialContent;
        reply.headers.emplace_back("Content-Range", range::contentRange(selection, *size));
        first  = selection.first;
        length = selection.length;
    }
    reply.contentLength = length;
    reply.body = [file = std::make_shared<fs::File>(std::move(file)), first, remaining = length, positioned = first == 0](std::span<char> out) mutable {
        if (!positioned) {
            if (!file->seek(first))
                throw std::runtime_error("The file cannot seek");
            positioned = true;
        }
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(out.size(), remaining));
        if (count == 0)
            return std::size_t{0};
        const auto read = file->read(out.first(count));
        remaining      -= read;
        return read;
    };
    return reply;
}

template <networking::Features Net, fs::Provider FS, BuffersPolicyType Policy = DefaultBuffersPolicy>
class RequestHandler {
public:
    explicit RequestHandler(std::filesystem::path root, detail::BoundContentPolicy policy = detail::BoundContentPolicy{})
        : fs(root), contentPolicy(std::move(policy)) { }
    ~RequestHandler()                                = default;
    RequestHandler(const RequestHandler&)            = default;
    RequestHandler(RequestHandler&&)                 = default;
    RequestHandler& operator=(const RequestHandler&) = default;
    RequestHandler& operator=(RequestHandler&&)      = default;

    /// The secret prefixes of the server (Server::addSecretPrefix): a path they cover is never written to the debug logs.
    void keepSecret(std::shared_ptr<const routing::SecretPrefixes> prefixes) {
        secrets = std::move(prefixes);
    }

    /// The content policy the handler checks upgrades with; the server also takes its deployment headers from it.
    [[nodiscard]] const detail::BoundContentPolicy& policy() const noexcept {
        return contentPolicy;
    }

    /** @brief Per-handler gzip cache counters and retained storage; read on the server context. */
    [[nodiscard]] gzip::ValidatedCache::Statistics fallbackCacheStatistics() const {
        return fallbackCache.statistics();
    }

    struct Prepared {
        Response response;
        bool     needsDecode      = false;
        bool     head             = false;
        bool     identityFallback = false;
        /// An unencoded file of known size, left unread to be streamed (asynchronous requests only).
        std::unique_ptr<fs::File> file{};
        /// The part of `file` a `Range` request selected: its first byte, and how many bytes follow (206).
        bool          partial = false;
        std::uint64_t offset  = 0;
        std::uint64_t length  = 0;
        std::size_t   limit   = maxDecodedAssetSize<Policy>();
    };

    // Explicit synchronous low-level API; Server always uses prepareRequest and the owned worker.
    Response handleRequest(Request request) {
        return prepare(std::move(request), false).response;
    }
    /// `quiet`: the path is not written to the debug logs (a secret the server recognized beyond this handler's view).
    Prepared prepareRequest(Request request, bool quiet = false) {
        return prepare(std::move(request), true, quiet);
    }

    template <typename Lease>
    Response finish(Prepared prepared, Lease& lease) {
        if (!lease)
            return encodingError(Response::serviceUnavailable);
        if (!lease.valid() || lease.decoded().size() > maxDecodedAssetSize<Policy>())
            return encodingError(Response::internalServerError);
        fallbackCache.remember(lease.encoded(), lease.decoded());
        prepared.response.content = lease.takeBody();
        prepared.response.headers.emplace_back("Content-Length", std::to_string(lease.decoded().size()));
        return std::move(prepared.response);
    }

private:
    Prepared prepare(Request request, bool asynchronous, bool quiet = false) {
        auto requestPath = filePath(request.uri, quiet);
        if (!requestPath)
            return {Response::getStatusResponse(Response::badRequest)};
        switch (request.method) {
            case Request::Method::Get:
                if (auto upgrade = webSocketUpgrade(request))
                    return {std::move(*upgrade)};
                [[fallthrough]];
            case Request::Method::Head:
                break;
            default:
                return {Response::getStatusResponse(Response::notImplemented)};
        }
        Prepared result;
        result.head    = request.method == Request::Method::Head;
        auto& response = result.response;
        if (auto error = readFile(request, *requestPath, result, asynchronous)) {
            response           = std::move(*error);
            result.needsDecode = false;
            return result;
        }
        response.statusCode = result.partial ? Response::partialContent : Response::ok;
        const auto type     = MimeType(requestPath->extension().string());
        response.headers.emplace_back("Content-Type", type.toString());
        if (type.type == MimeType::html && !contentPolicy.options().htmlCacheControl.empty())
            response.headers.emplace_back("Cache-Control", contentPolicy.options().htmlCacheControl);
        if (!result.needsDecode) {
            if (!response.getHeaderValue("Content-Length"))
                response.headers.emplace_back("Content-Length", std::to_string(response.content.size()));
            if (result.head)
                response.content.clear();
        }
        // Only an unencoded file of known size is served by ranges, and it announced them when it was opened.
        if (!response.getHeaderValue("Accept-Ranges"))
            response.headers.emplace_back("Accept-Ranges", "none");
        return result;
    }

    // The file a request URI names, or nothing when the URI is not a safe absolute path.
    std::optional<std::filesystem::path> filePath(const std::string& uri, bool quiet = false) const {
        // The query is not part of the file name; it is cut before decoding, so "%3F" stays in the name. A '+' of a URL path
        // is literal, as for the routes, the spaces and the path of a WebSocket upgrade (UI::path): "/a+b/" is "a+b/".
        const auto rawPath    = std::string_view(uri).substr(0, uri.find('?'));
        auto       requestUri = uri::decode(rawPath, false);
        const bool secret     = quiet || routing::mentionsServices(uri) || routing::mentionsServices(requestUri) || (secrets && secrets->masked(uri));
        if (!secret)
            log::debug("Request path - raw:'{}' decoded:'{}'", rawPath, requestUri);  // never the query
        if (!isSafePath(requestUri))
            return {};
        auto requestPath = std::filesystem::path(requestUri).relative_path();
        if (!secret)
            log::debug("  -> requestPath : {}", requestPath.string());
        if (!requestPath.has_filename())
            requestPath /= "index.html";
        return requestPath;
    }

    // The rule of routing::splitTarget, which a WebSocket upgrade follows: an absolute path without ".." or a control character.
    static bool isSafePath(std::string_view path) {
        if (!path.starts_with('/') || path.find("..") != std::string_view::npos)
            return false;
        return std::none_of(path.begin(), path.end(), [](char c) {
            return static_cast<unsigned char>(c) < 32 || c == 127;
        });
    }

    std::optional<Response> webSocketUpgrade(const Request& request) const {
        if (!request.isUpgradeRequest("websocket"))
            return {};
        const auto origins = request.getHeadersValues("Origin");
        if (origins.size() > 1 || !contentPolicy.allowsBridge(origins.empty() ? std::nullopt : std::optional<std::string_view>{origins.front()}))
            return rejectWebSocketOrigin();
        auto key = request.getHeaderValue("Sec-WebSocket-Key");
        if (!key)
            return {};
        Response response;
        response.statusCode = Response::StatusCode::switchingProtocols;
        response.headers.emplace_back("Upgrade", "websocket");
        response.headers.emplace_back("Connection", "Upgrade");
        response.headers.emplace_back("Sec-WebSocket-Accept", websocket::getHashedSecKey(key.value()));
        response.headers.emplace_back("Sec-WebSocket-Protocol", "WebFront_0.1");
        return response;
    }

    static Response rejectWebSocketOrigin() {
        constexpr std::string_view reason = "WebFront: WebSocket Origin rejected by content policy. Check contentPolicy.bridgeAllowedOrigins "
                                            "and allowMissingOrigin; wildcard binds authorize loopback only.";
        log::warn("{}", reason);
        Response response;
        response.statusCode = Response::forbidden;
        response.content    = std::string(reason) + "\n";
        response.headers.emplace_back("Content-Length", std::to_string(response.content.size()));
        response.headers.emplace_back("Content-Type", "text/plain; charset=utf-8");
        return response;
    }

    // Reads the file into the response content, or returns the error response.
    std::optional<Response> readFile(const Request& request, const std::filesystem::path& requestPath, Prepared& prepared, bool asynchronous) {
        auto file = fs.open(requestPath);
        if (!file)
            return Response::getStatusResponse(Response::notFound);
        auto&      response       = prepared.response;
        const bool fallback       = file->isEncoded() && encoding::isGzip(file->getEncoding()) && !request.acceptsEncoding(file->getEncoding())
                                    && request.acceptsEncoding("identity");
        prepared.identityFallback = fallback;
        if (asynchronous && !file->isEncoded()) {
            if (const auto size = file->knownSize()) {
                response.headers.emplace_back("Accept-Ranges", "bytes");
                if (file->entityTag())
                    response.headers.emplace_back("ETag", *file->entityTag());
                // Range is defined for GET only (RFC 9110 §14.2): HEAD describes the full response.
                const auto selection = request.method == Request::Method::Get ? range::select(request, *size, file->entityTag()) : range::Selection{};
                if (selection.outcome == range::Outcome::unsatisfiable) {
                    // As in fileReply: the status and Content-Range say it all, there is no payload.
                    Response unsatisfiable;
                    unsatisfiable.statusCode = Response::rangeNotSatisfiable;
                    unsatisfiable.headers.emplace_back("Content-Length", "0");
                    unsatisfiable.headers.emplace_back("Content-Range", range::unsatisfiedContentRange(*size));
                    unsatisfiable.headers.emplace_back("Accept-Ranges", "bytes");
                    return unsatisfiable;
                }
                prepared.length = *size;
                if (selection.outcome == range::Outcome::partial) {
                    prepared.partial = true;
                    prepared.offset  = selection.first;
                    prepared.length  = selection.length;
                    response.headers.emplace_back("Content-Range", range::contentRange(selection, *size));
                }
                response.headers.emplace_back("Content-Length", std::to_string(prepared.length));
                if (prepared.head)
                    return {};
                prepared.file = std::make_unique<fs::File>(std::move(*file));
                return {};
            }
        }
        const auto            inputLimit = asynchronous && fallback ? maxEncodedAssetSize : std::numeric_limits<std::size_t>::max();
        std::array<char, 512> buffer{};
        while (auto bytesRead = file->read(buffer)) {
            if (bytesRead > inputLimit - response.content.size())
                return encodingError(Response::internalServerError);
            response.content.append(buffer.data(), bytesRead);
        }
        if (!file->isEncoded())
            return {};
        return negotiateEncoding(request, file->getEncoding(), prepared, asynchronous);
    }

    static Response encodingError(Response::StatusCode code) {
        auto error = Response::getStatusResponse(code);
        error.headers.emplace_back("Vary", "Accept-Encoding");
        return error;
    }

    std::optional<Response> negotiateEncoding(const Request& request, std::string_view coding, Prepared& prepared, bool asynchronous) {
        auto& response = prepared.response;
        response.headers.emplace_back("Vary", "Accept-Encoding");
        if (request.acceptsEncoding(coding)) {
            response.headers.emplace_back("Content-Encoding", coding);
            return {};
        }
        if (!request.acceptsEncoding("identity") || !encoding::isGzip(coding))
            return encodingError(Response::notAcceptable);
        if (asynchronous) {
            if (auto cached = fallbackCache.lookup(response.content, prepared.limit, prepared.head)) {
                if (!cached->allowed)
                    return encodingError(Response::internalServerError);
                response.headers.emplace_back("Content-Length", std::to_string(cached->length));
            } else {
                prepared.needsDecode = true;
            }
            return {};
        }
        auto decoded = fallbackCache.resolve(response.content, maxDecodedAssetSize<Policy>(), request.method == Request::Method::Head);
        if (!decoded)
            return encodingError(Response::internalServerError);
        response.headers.emplace_back("Content-Length", std::to_string(*decoded));
        return {};
    }

    FS                                             fs;
    detail::BoundContentPolicy                     contentPolicy;
    gzip::ValidatedCache                           fallbackCache{maxDecodedAssetCacheSize<Policy>()};
    std::size_t                                    maxEncodedAssetSize{gzip::decodeLimits<Policy>().encoded};
    std::shared_ptr<const routing::SecretPrefixes> secrets;
};

template <networking::Features Net, fs::Provider FS, BuffersPolicyType Policy = DefaultBuffersPolicy, typename Decode = gzip::Decoder>
class Server {
public:
    Server(std::string_view                  address,
           std::string_view                  port,
           std::filesystem::path             docRoot     = ".",
           ContentPolicy                     policy      = {},
           Decode                            decode      = {},
           std::shared_ptr<tls::Credentials> credentials = {})
        : acceptor(ioContext),
          // The policy is checked before the bind: an invalid one is reported as such, even when the port is in use.
          listeningPort((detail::BoundContentPolicy::validate(policy), configureTransport(std::move(credentials)), bind(address, port))),
          requestHandler(docRoot,
                         detail::BoundContentPolicy{detail::applicationOrigin(address, listeningPort, networking::secureTransport<Net>), std::move(policy)}),
          decodeExecutor(gzip::decodeLimits<Policy>(), std::move(decode)) {
        requestHandler.keepSecret(secrets);
        spawn(acceptConnections());
    }
    ~Server() noexcept {
        drainUntilJoined();
    }
    Server(const Server&)            = delete;
    Server(Server&&)                 = delete;
    Server& operator=(const Server&) = delete;
    Server& operator=(Server&&)      = delete;

    /// The bounds of persistent connections; they apply to the requests answered from now on. A provider without
    /// `ResumeAfter` cannot bound an idle wait: its connections close after every response. Call on the context's
    /// thread, or before it runs.
    void setKeepAlive(KeepAliveOptions options) noexcept {
        keepAliveOptions = options;
    }

    /// The bound port, including the OS-assigned port when constructed with "0".
    const std::string& port() const noexcept {
        return listeningPort;
    }

    void run() {
        ioContext.run();
    }
    void runOne() {
        ioContext.run_one();
    }

    /// Thread-safe. Cancels the acceptor and the connections, and makes run() return.
    void stop() {
        log::info("Stopping HTTP server...");
        tasks.requestStop();
        decodeExecutor.stop();
        routeWorker.stop();
        fileWorker.stop();
        ioContext.stop();
    }

    /// Runs the cancelled tasks to completion, so that no connection outlives the objects its handlers use.
    /// To be called from the thread owning the context, once nothing else runs it.
    void drain() {
        decodeExecutor.stop();
        decodeExecutor.join();
        // The cancelled tasks are pumped before the workers are joined: a handler may wait for what the cleanup
        // of a cancelled task does, and the tasks awaiting a running job end when that job returns.
        routeWorker.stop();
        fileWorker.stop();
        // A task awaiting a job the workers are still running has no work in the context until that job returns: it is
        // pending, not stalled. Only a scope that stays idle while the workers did nothing is reported (std::logic_error).
        for (;;) {
            const auto route = routeWorker.activity(), file = fileWorker.activity();
            try {
                tasks.drain(ioContext);
                break;
            } catch (const std::logic_error&) {
                if (!route.busy && !file.busy && route == routeWorker.activity() && file == fileWorker.activity())
                    throw;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        routeWorker.join();
        fileWorker.join();
    }

    /** @brief Destructor-safe join, retaining ownership until every task has finished. */
    void drainUntilJoined() noexcept {
        decodeExecutor.stop();
        decodeExecutor.join();
        routeWorker.stop();
        fileWorker.stop();
        tasks.drainUntilJoined(ioContext);
        routeWorker.join();
        fileWorker.join();
    }

    /** @brief Scope shared with upgraded connections; the server must outlive them. */
    networking::TaskScope& taskScope() noexcept {
        return tasks;
    }
    [[nodiscard]] const networking::TaskScope& taskScope() const noexcept {
        return tasks;
    }

    /** @brief Starts an application coroutine on the server context and owns it through shutdown. */
    TaskHandle startTask(Task task) {
        TaskHandle handle;
        // Register cancellation before associating, including a concurrent close.
        auto registration = std::make_unique<detail::TaskRegistration>(handle, tasks.stopToken());
        if (!networking::Spawn(tasks, Net::Scheduler(acceptor), detail::ownedTask(std::move(task), std::move(registration))))
            handle.requestStop();
        return handle;
    }

    /** @brief A sender completing on the server context after the duration, or stopped first by its stop token. */
    template <typename Rep, typename Period>
    auto resumeAfter(std::chrono::duration<Rep, Period> duration) {
        return Net::ResumeAfter(acceptor, duration);
    }

    /// Answers the `GET` and `HEAD` requests under `prefix` with `handler` (see RouteTable::add for the
    /// prefix rules). The route lasts as long as the returned registration; it never masks the embedded
    /// `WebFront.js`, and takes precedence over the file providers. Thread-safe.
    [[nodiscard]] RouteTable::Registration
    addRoute(std::string prefix, RouteHandler handler, bool secretPath = false, std::function<void(RouteReply&)> harden = {}) {
        return routes.add(std::move(prefix), std::move(handler), secretPath, std::move(harden));
    }

    /// The same, with the options of RouteOptions (`POST` accepted with a bounded body...).
    [[nodiscard]] RouteTable::Registration addRoute(std::string prefix, RouteHandler handler, RouteOptions options) {
        return routes.add(std::move(prefix), std::move(handler), std::move(options));
    }

    /// Answers the root path "/" (any query) before the file providers, which would serve its `index.html`: a lobby that
    /// redirects to a new session, for instance. Every other path keeps its routing, and the root of a space under a mount
    /// ("/s/abc/") still serves its `index.html`. One root route at a time (std::invalid_argument); see RouteTable::addRoot.
    [[nodiscard]] RouteTable::Registration addRootRoute(RouteHandler handler, RouteOptions options = {}) {
        return routes.addRoot(std::move(handler), std::move(options));
    }

    /// Called, on the context's thread, with the socket of a connection upgraded to a WebSocket. A handler that also takes a
    /// `const UpgradeSpace&` receives the space of the upgrade, as its mount resolved it (empty outside the mounts), and the
    /// path of the upgrade request.
    template <typename Handler>
    void onUpgrade(Handler&& handler) {
        if constexpr (std::invocable<Handler&, typename Net::Socket&&, const UpgradeSpace&>)
            upgradeHandler = std::forward<Handler>(handler);
        else
            upgradeHandler = [forward = std::forward<Handler>(handler)](typename Net::Socket&& socket, const UpgradeSpace&) mutable {
                forward(std::move(socket));
            };
    }

    /** @brief Serves the paths under `prefix` (absolute, ending with '/', as a route prefix) as a family of spaces: a request
     * for `prefix + segment + "/" + rest`, a WebSocket upgrade included, belongs to the space `segment`. `resolver` is
     * called on the server context with the decoded segment of each such request; unless it refuses, the request is
     * served as `"/" + rest` would be at the root (the space's routes, then the server's, then the file providers), and an
     * upgrade hands its socket to the onUpgrade handler with the space's path. `prefix + segment`, without the slash that
     * relative URLs need, is redirected to it. Prefixes of two mounts never overlap (std::invalid_argument). Thread-safe.
     */
    void mount(std::string prefix, MountResolver resolver) {
        if (!resolver)
            throw std::invalid_argument("A mount needs a resolver");
        if (!RouteTable::validPrefix(prefix))
            throw std::invalid_argument("Invalid mount prefix '" + prefix + "'");
        std::scoped_lock lock{mountsMutex};
        for (const auto& other : mounts)
            if (other.first.starts_with(prefix) || prefix.starts_with(other.first))
                throw std::invalid_argument("Mount prefix '" + prefix + "' collides with '" + other.first + "'");
        mounts.emplace_back(std::move(prefix), std::make_shared<const MountResolver>(std::move(resolver)));
    }

    /** @brief Declares that the segment following `prefix` (absolute, ending with '/', as a route prefix) is a secret, a
     * capability such as a session's identifier: the server never writes it to its logs, whatever answers the request (a
     * file, a route, a WebSocket upgrade, a failure). It logs "/s/<id>/index.html" with a star in place of the segment,
     * other paths as before, and never the message of an error raised while serving a covered path, which may quote it.
     * The segment of a mount is always masked so; this covers the paths outside the mounts, the prefix of a mount, and the
     * paths within a space as it reads them. Prefixes may overlap; a declaration lasts as long as the server. Throws std::invalid_argument for a
     * malformed prefix. Thread-safe.
     */
    void addSecretPrefix(std::string_view prefix) {
        if (!RouteTable::validPrefix(prefix))
            throw std::invalid_argument("Invalid secret prefix '" + std::string(prefix) + "'");
        secrets->add(prefix);
    }

    [[nodiscard]] auto fallbackDecodeStatistics() const {
        return decodeExecutor.statistics();
    }
    [[nodiscard]] auto fallbackCacheStatistics() const {
        auto result    = requestHandler.fallbackCacheStatistics();
        result.decodes = decodeExecutor.statistics().decodes;
        return result;
    }

private:
    typename Net::IoContext                  ioContext;
    typename Net::Acceptor                   acceptor;
    std::string                              listeningPort;
    networking::TaskScope                    tasks;
    RequestHandler<Net, FS, Policy>          requestHandler;
    gzip::DecodeExecutor<Decode>             decodeExecutor;
    RouteTable                               routes;
    std::shared_ptr<routing::SecretPrefixes> secrets = std::make_shared<routing::SecretPrefixes>();
    // Route handlers may block for as long as they like: they get their own threads, so that the files of the
    // providers (WebFront.js, pages) keep flowing for the other browsers.
    BlockingWorker                                                            routeWorker{4};
    BlockingWorker                                                            fileWorker{2};
    std::function<void(typename Net::Socket&&, const UpgradeSpace&)>          upgradeHandler;
    KeepAliveOptions                                                          keepAliveOptions;
    std::atomic<std::size_t>                                                  idleConnections{0};
    mutable std::mutex                                                        mountsMutex;  // guards mounts, added from any thread
    std::vector<std::pair<std::string, std::shared_ptr<const MountResolver>>> mounts;

    /// A request under a mount: the reply that answers it instead (refusal, redirection), or what it is served as.
    struct Mounted {
        std::optional<RouteReply>         reply;
        std::string                       space;   ///< The path of the mount and segment, "/s/abc/".
        std::string                       prefix;  ///< The prefix of the mount, "/s/": the logs mask the segment that follows it.
        std::string                       uri;     ///< The target within the space, encoded again: "/rest?query".
        std::shared_ptr<const RouteTable> routes;
        std::shared_ptr<void>             target;  ///< MountAnswer::target.
    };

    std::optional<Mounted> resolveMount(const Request& request) const {
        // The segment is cut in the path as it came, each segment decoded on its own: an encoded separator ("%2F") stays
        // inside its segment, where it names no space, instead of becoming a boundary that would select another one.
        const auto                           raw = std::string_view(request.uri).substr(0, request.uri.find('?'));
        std::vector<std::string>             segments;
        std::string                          prefix;
        std::shared_ptr<const MountResolver> resolver;
        {
            std::scoped_lock lock{mountsMutex};
            if (mounts.empty())
                return {};  // an application without mounts pays nothing more per request
            segments = routing::decodedSegments(raw);
            // A target at or under a prefix, read either way (whole or segment by segment), and even one that is not a safe
            // path, belongs to the mount: nothing there falls through to the application, which would read it as its own.
            // The prefix's name without its slash ("/s", or "/WebFront.js" for "/WebFront.js/") is not under it.
            const auto decoded = routing::collapseSegments(uri::decode(raw, false));
            for (const auto& [candidate, found] : mounts) {
                const auto own = routing::decodedSegments(candidate);
                if (decoded.starts_with(candidate) || (segments.size() > own.size() && std::equal(own.begin(), own.end(), segments.begin()))) {
                    prefix   = candidate;
                    resolver = found;
                }
            }
        }
        if (!resolver)
            return {};
        Mounted    mounted;
        const auto notFound = [&mounted] {
            mounted.reply = textReply(Response::notFound, "Not Found\n");
            return mounted;
        };
        const auto split = routing::splitTarget(request.uri);
        if (!split)
            return notFound();  // not a safe path (a control character, "..")
        const auto& query = split->second;
        // The prefix is read as the root reads a path (its empty and "." segments dropped), but the segment is the very piece
        // that follows it: an empty or "." one names no space, where normalizing would let the next piece take its place.
        const auto  prefixSegments = routing::decodedSegments(prefix);
        const auto  pieces         = routing::decodedSegments(raw, true);
        std::size_t index = 0, matched = 0;
        for (; index < pieces.size() && matched < prefixSegments.size(); ++index) {
            if (pieces[index].empty() || pieces[index] == ".")
                continue;
            if (pieces[index] != prefixSegments[matched])
                return notFound();  // under the prefix once decoded, but not segment by segment
            ++matched;
        }
        if (matched < prefixSegments.size() || index >= pieces.size())
            return notFound();  // the prefix alone
        const auto& segment = pieces[index];
        if (!routing::validSegment(segment))
            return notFound();
        std::vector<std::string_view> within;  // the segments after the space's, normalized as at the root
        for (auto next = index + 1; next < pieces.size(); ++next)
            if (!pieces[next].empty() && pieces[next] != ".")
                within.push_back(pieces[next]);
        const bool trailingSlash = raw.ends_with('/');
        if (index + 1 == pieces.size()) {
            // The relative URLs of a page resolve against its directory: "/s/abc" must become "/s/abc/".
            if (request.isUpgradeRequest("websocket"))
                return notFound();
            mounted.reply = textReply(Response::movedPermanently, "");
            mounted.reply->headers.emplace_back("Location", prefix + uri::encode(segment) + "/" + (query.empty() ? "" : "?" + query));
            return mounted;
        }
        std::string rest = "/";
        for (std::size_t part = 0; part < within.size(); ++part)
            rest += uri::encode(within[part]) + (part + 1 < within.size() || trailingSlash ? "/" : "");
        MountAnswer answer;
        try {
            answer = (*resolver)(segment);
        } catch (const std::exception&) {
            // The message may quote the segment, which can be a session's secret.
            log::warn("The resolver of the mount {} failed (the error is not logged: it may quote the segment)", secrets->logged(prefix));
            answer.refusal = textReply(Response::internalServerError, "Internal Server Error\n");
        } catch (...) {
            log::warn("The resolver of the mount {} failed with an exception which is not a std::exception", secrets->logged(prefix));
            answer.refusal = textReply(Response::internalServerError, "Internal Server Error\n");
        }
        if (answer.refusal) {
            mounted.reply = std::move(answer.refusal);
            return mounted;
        }
        mounted.space  = prefix + segment + "/";
        mounted.prefix = prefix;
        mounted.uri    = rest + (query.empty() ? "" : "?" + query);
        mounted.routes = std::move(answer.routes);
        mounted.target = std::move(answer.target);
        return mounted;
    }

    // The headers of the content policy (Referrer-Policy...) that a reply does not set itself; never on a WebSocket upgrade.
    void addDeploymentHeaders(Response& response) const {
        if (response.statusCode == Response::switchingProtocols)
            return;
        requestHandler.policy().forEachResponseHeader([&response](std::string_view name, std::string_view value) {
            if (!response.getHeaderValue(name))
                response.headers.emplace_back(name, value);
        });
    }

    /// One of the maxIdleConnections: taken when a response announces that its connection stays open, so that concurrent
    /// responses cannot exceed the bound, and given back once the next request arrived or the connection ended.
    class IdleSlot {
    public:
        IdleSlot()                           = default;
        IdleSlot(const IdleSlot&)            = delete;
        IdleSlot& operator=(const IdleSlot&) = delete;
        ~IdleSlot() {
            release();
        }
        bool take(std::atomic<std::size_t>& count, std::size_t limit) {
            release();
            if (count.fetch_add(1) >= limit) {
                --count;
                return false;
            }
            taken = &count;
            return true;
        }
        void release() noexcept {
            if (auto* count = std::exchange(taken, nullptr))
                --*count;
        }

    private:
        std::atomic<std::size_t>* taken = nullptr;
    };

    /// What one request leaves to its connection.
    struct Exchange {
        std::size_t  answered = 0;      ///< Requests already answered on the connection.
        bool         persist  = false;  ///< The connection waits for another request.
        bool         upgraded = false;  ///< The socket goes to the WebSocket handler.
        bool         ended    = false;  ///< Nothing more to do: the peer left, or the idle wait ran out.
        UpgradeSpace space{};           ///< The space of an upgrade.
        IdleSlot     slot{};            ///< Held while the connection is kept for its next request.
    };

    static constexpr bool boundsIdleConnections = requires(typename Net::Acceptor& a) { Net::ResumeAfter(a, std::chrono::milliseconds{1}); };

    // Whether the response about to be sent leaves its connection open: the request allowed it, the response has a
    // framed length and succeeded, and the bounds are not reached. Sets what toBuffers announces.
    void decidePersistence(Response& response, bool requestAllows, Exchange& exchange) {
        response.keepAlive = boundsIdleConnections && requestAllows && !tasks.stopRequested() && static_cast<int>(response.statusCode) >= 200
                             && static_cast<int>(response.statusCode) < 400 && response.getHeaderValue("Content-Length")
                             && keepAliveOptions.idleTimeout.count() > 0 && exchange.answered + 1 < keepAliveOptions.maxRequests
                             && exchange.slot.take(idleConnections, keepAliveOptions.maxIdleConnections);
        exchange.persist   = response.keepAlive;
    }

    // Closes the connection after `delay` unless `settled` ends the wait first, by requesting `expired`.
    networking::Task expireAfter(std::chrono::milliseconds                            delay,
                                 std::shared_ptr<networking::ex::inplace_stop_source> expired,
                                 std::shared_ptr<networking::ex::inplace_stop_source> settled) {
        if constexpr (boundsIdleConnections)
            co_await networking::ex::write_env(Net::ResumeAfter(acceptor, delay), networking::ex::prop{networking::ex::get_stop_token, settled->get_token()});
        expired->request_stop();
        co_return;  // a coroutine also for a provider without ResumeAfter, whose co_await is discarded (MSVC)
    }

    // Sends a reply the server did not get from a route (a mount's refusal or redirection).
    networking::Task sendReply(typename Net::Socket& socket, bool head, RouteReply reply, bool requestAllows, Exchange& exchange) {
        Response response;
        try {
            routing::validateReply(reply);
            response.statusCode = reply.status;
            for (auto& [name, value] : reply.headers)
                response.headers.emplace_back(name, value);
            if (reply.contentLength)
                response.headers.emplace_back("Content-Length", std::to_string(*reply.contentLength));
            else if (!reply.body)
                response.headers.emplace_back("Content-Length", "0");
        } catch (const std::exception&) {
            // The message may quote a header the resolver built from the segment, a session's secret.
            log::warn("A mount's reply is invalid (the error is not logged: it may quote the segment)");
            response   = Response::getStatusResponse(Response::internalServerError);
            reply.body = nullptr;
        }
        if (head)
            response.content.clear();
        addDeploymentHeaders(response);
        decidePersistence(response, requestAllows && (head || reply.body || reply.contentLength.value_or(0) == 0), exchange);
        co_await Net::Send(socket, response.toBuffers<Net>());
        if (!head && reply.body) {
            bool complete = false;
            co_await streamBody(routeWorker, socket, std::move(reply.body), reply.contentLength, "Mount reply", true, &complete);
            exchange.persist = exchange.persist && complete;
        }
    }

    void configureTransport(std::shared_ptr<tls::Credentials> credentials) {
        if constexpr (networking::secureTransport<Net>) {
            if (!credentials)
                throw std::invalid_argument("WebFront: missing TLS credentials");
            acceptor.credentials = std::move(credentials);
        } else if (credentials) {
            throw std::invalid_argument("WebFront: TLS credentials require the HTTPS provider");
        }
    }

    // Cancels a handshake that outlives Net::handshakeTimeout, unless `settled` ends the wait first.
    networking::Task handshakeDeadline(std::shared_ptr<networking::ex::inplace_stop_source> expired,
                                       std::shared_ptr<networking::ex::inplace_stop_source> settled) {
        if constexpr (networking::secureTransport<Net>)
            co_await networking::ex::write_env(Net::ResumeAfter(acceptor, Net::handshakeTimeout),
                                               networking::ex::prop{networking::ex::get_stop_token, settled->get_token()});
        expired->request_stop();
    }

    networking::Task closeResponse(typename Net::Socket& socket) {
        if constexpr (networking::secureTransport<Net>)
            co_await Net::Close(socket);
        else
            socket.shutdown(Net::Socket::shutdown_both);
        co_return;
    }

    std::string bind(std::string_view address, std::string_view requestedPort) {
        try {
            const auto endpoint = Net::Resolve(address, requestedPort);
            acceptor.open(endpoint.protocol());
#ifdef _WIN32
            // SO_REUSEADDR lets Winsock bind a second socket to a port in use and then deals the connections out unpredictably, so
            // two applications would answer each other's requests. SO_EXCLUSIVEADDRUSE makes the second bind fail instead.
            if constexpr (requires { acceptor.native_handle(); }) {
                const BOOL exclusive = TRUE;
                if (::setsockopt(static_cast<SOCKET>(acceptor.native_handle()),
                                 SOL_SOCKET,
                                 SO_EXCLUSIVEADDRUSE,
                                 reinterpret_cast<const char*>(&exclusive),
                                 sizeof exclusive)
                    != 0)
                    throw std::system_error(::WSAGetLastError(), std::system_category(), "SO_EXCLUSIVEADDRUSE");
            }
#else
            acceptor.set_option(typename Net::Acceptor::reuse_address(true));  // rebinding after a restart; POSIX still refuses a port in use
#endif
            acceptor.bind(endpoint);
            acceptor.listen();
        } catch (const std::system_error& error) {
            // Name the address and port: the bare "bind: Address already in use" does not say which server failed.
            throw std::system_error(error.code(),
                                    "WebFront cannot listen on " + std::string(address) + ":" + std::string(requestedPort) + ": " + error.code().message()
                                        + (error.code() == std::errc::address_in_use
                                               ? " (another instance may use this port; set WEBFRONT_PORT=0 or WebFrontConfig::port to \"0\" for a free port)"
                                               : ""));
        }
        // The port really bound, whatever the request said: the resolver also accepts "00", "65536" or a service name.
        if constexpr (requires { acceptor.local_endpoint().port(); })
            return std::to_string(acceptor.local_endpoint().port());
        else
            return std::string(requestedPort);  // Preserve legacy providers/mocks which have no endpoint query.
    }

    void spawn(networking::Task task) {
        networking::Spawn(tasks, Net::Scheduler(acceptor), std::move(task));
    }

    // A failed accept (an aborted connection, no file descriptor left...) must not end the accepting.
    networking::Task acceptConnections() {
        while (!tasks.stopRequested()) {
            try {
                spawn(serve(co_await Net::Accept(acceptor)));
            } catch (const std::system_error& error) {
                if (error.code() == std::errc::operation_canceled)
                    co_return;
                log::error("Accept failed: {}", error.what());
            }
        }
    }

    struct RouteMatch {
        std::shared_ptr<const RouteTable::Entry> route;
        std::string                              path, query;
    };

    // A request, other than a WebSocket upgrade, under a registered prefix. Every method under a prefix
    // belongs to the route (405 for those it does not serve): its URLs never fall through to the providers.
    // The routes of a space (`own`) come before the server's. Under a mount (`mounted`), the server's root route belongs
    // to the application, not to the spaces: "/s/abc/" still serves the space's index.html.
    std::optional<RouteMatch> matchRoute(const Request& request, const RouteTable* own = nullptr, bool mounted = false) const {
        if (request.isUpgradeRequest("websocket"))
            return {};
        auto split = routing::splitTarget(request.uri);
        if (!split)
            return {};
        auto route = own ? own->find(split->first) : nullptr;
        if (!route)
            route = routes.find(split->first, !mounted);
        if (!route)
            return {};
        return RouteMatch{std::move(route), std::move(split->first), std::move(split->second)};
    }

    // Sends a body read on the worker in chunks of at most emissionBufferSize bytes, each read after the
    // previous one was sent (back-pressure). A failure cannot change the status line already sent: it is
    // logged, and the caller closes the connection, which the client sees as a truncated body.
    networking::Task streamBody(BlockingWorker&                             worker,
                                typename Net::Socket&                       socket,
                                std::function<std::size_t(std::span<char>)> body,
                                std::optional<std::uint64_t>                length,
                                std::string                                 label,
                                bool                                        secret   = false,
                                bool*                                       complete = nullptr) {
        try {
            std::vector<char> chunk(Policy::emissionBufferSize);
            std::uint64_t     sent = 0;
            for (;;) {
                std::size_t count = 0;
                co_await networking::ex::continues_on(worker.run([&] {
                    count = body(chunk);
                }),
                                                      Net::Scheduler(socket));
                if (count == 0)
                    break;
                if (count > chunk.size() || (length && count > *length - sent))
                    throw std::length_error("The body is longer than announced");
                sent += count;
                std::vector<typename Net::ConstBuffer> buffers{Net::Buffer(static_cast<const char*>(chunk.data()), count)};
                co_await Net::Send(socket, buffers);
            }
            if (length && sent != *length)
                throw std::length_error("The body is shorter than announced");
            if (complete)
                *complete = true;
        } catch (const std::exception& error) {
            // The message of a handler can quote the request path, which holds a token on a secret route.
            if (secret)
                log::warn("{} ended its response early (the error is not logged)", label);
            else
                log::warn("{} ended its response early: {}", label, error.what());
        } catch (...) {
            log::warn("{} ended its response early: unknown exception", label);
        }
    }

    // Runs the handler on the worker, then streams its body in chunks of at most emissionBufferSize bytes,
    // each read on the worker and sent before the next is read (back-pressure). Closing the connection
    // fails the pending send and ends the response; the stop request of the server cancels the awaits.
    // `received` views the bytes that followed the headers in `buffer`, the reception buffer of serve(), which outlives this
    // call: nothing is copied unless a POST needs the rest of its body, and then only the bytes the body owns.
    // `label` names the route in the logs, its prefix masked as the request's path is; `secret`, the errors are not logged.
    networking::Task serveRoute(typename Net::Socket& socket,
                                Request               request,
                                RouteMatch            match,
                                std::string_view      received,
                                std::span<char>       buffer,
                                std::string           label,
                                bool                  secret,
                                Exchange&             exchange) {
        const bool head = request.method == Request::Method::Head;
        const bool post = request.method == Request::Method::Post && match.route->postBodyLimit.has_value();
        RouteReply reply;
        Response   response;
        // The route's policy for the answers the server writes itself; the type and disposition stay those of the error page.
        const auto sameHeader = [](std::string_view a, std::string_view b) {
            return std::ranges::equal(a, b, [](char x, char y) {
                return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
            });
        };
        const auto hardenError = [&] {
            if (!match.route->harden)
                return;
            RouteReply policy;
            match.route->harden(policy);
            for (auto& [name, value] : policy.headers)
                if (!sameHeader(name, "Content-Type") && !sameHeader(name, "Content-Disposition"))
                    response.headers.emplace_back(name, value);
        };
        // The body of a POST outlives the handler: its answer may stream from the view it was given. `body` holds it only
        // when it did not come with the headers (then `view` is in the reception buffer of serve()); both live as long as this call.
        std::string      body;
        std::string_view view;
        bool             bodyRead = false;  // the whole announced body of a POST was read
        bool             unread   = false;  // bytes followed what this request owns: another request, never pipelined
        try {
            std::optional<Response::StatusCode> refusal;
            if (post) {
                const auto length = routing::contentLength(request);
                if (routing::hasField(request, "Transfer-Encoding"))
                    refusal = Response::notImplemented;  // no chunked bodies
                else if (!length)
                    refusal = Response::lengthRequired;
                else if (*length == routing::malformedLength)
                    refusal = Response::badRequest;
                else if (*length > *match.route->postBodyLimit)
                    refusal = Response::payloadTooLarge;
                else {
                    if (received.size() < *length && routing::expectsContinue(request)) {
                        // The client waits for this interim answer before it sends the body (curl does beyond 1 KiB).
                        const std::array<typename Net::ConstBuffer, 1> proceed{Net::Buffer(std::string_view{"HTTP/1.1 100 Continue\r\n\r\n"})};
                        co_await Net::Send(socket, proceed);
                    }
                    if (received.size() >= *length) {
                        view   = received.substr(0, *length);  // the body came with the headers; what follows would be another request
                        unread = received.size() > *length;
                    } else {
                        // A single allocation for a small body; a large one grows with what the client really sends.
                        body.reserve(std::min<std::size_t>(*length, buffer.size()));
                        body.assign(received);
                        while (body.size() < *length) {
                            const auto wanted = std::min<std::size_t>(*length - body.size(), buffer.size());
                            const auto count  = co_await Net::Receive(socket, Net::Buffer(buffer.data(), wanted));
                            if (count == 0)  // the client ended the connection before the announced length
                                co_return;
                            body.append(buffer.data(), count);
                        }
                        view = body;
                    }
                    bodyRead = true;
                }
            }
            if (!post)
                unread = !received.empty();
            if (!head && request.method != Request::Method::Get && !post) {
                response = Response::getStatusResponse(Response::methodNotAllowed);
                response.headers.emplace_back("Allow", match.route->postBodyLimit ? "GET, HEAD, POST" : "GET, HEAD");
                hardenError();
            } else if (refusal) {
                response = Response::getStatusResponse(*refusal);
                hardenError();
            } else {
                co_await networking::ex::continues_on(routeWorker.run([&] {
                    reply = match.route->handler(RouteRequest{request, match.path, match.query, view});
                    routing::validateReply(reply);
                }),
                                                      Net::Scheduler(socket));
                response.statusCode = reply.status;
                for (auto& [name, value] : reply.headers)
                    response.headers.emplace_back(name, value);
                if (reply.contentLength)
                    response.headers.emplace_back("Content-Length", std::to_string(*reply.contentLength));
                else if (!reply.body)
                    response.headers.emplace_back("Content-Length", "0");
            }
        } catch (const std::exception& error) {
            if (secret)
                log::warn("Route {} failed (the error is not logged: it may quote a secret)", label);
            else
                log::warn("Route {} failed: {}", label, error.what());
            response = Response::getStatusResponse(Response::internalServerError);
            hardenError();
            reply.body = nullptr;
        } catch (...) {
            log::warn("Route {} failed with an exception which is not a std::exception", label);
            response = Response::getStatusResponse(Response::internalServerError);
            hardenError();
            reply.body = nullptr;
        }
        const bool streaming = !head && reply.body;  // the built-in 405 has no reply.body
        if (head)
            response.content.clear();                // an error page keeps its Content-Length; HEAD never has a body
        addDeploymentHeaders(response);
        // A length announced without a producer leaves the client waiting for bytes: the connection cannot be reused.
        const bool promised = !head && !reply.body && reply.contentLength.value_or(0) != 0;
        decidePersistence(response, !unread && !promised && allowsPersistence(request, bodyRead), exchange);
        co_await Net::Send(socket, response.toBuffers<Net>());
        if (streaming) {
            bool complete = false;
            co_await streamBody(routeWorker, socket, std::move(reply.body), reply.contentLength, std::move(label), secret, &complete);
            exchange.persist = exchange.persist && complete;
        }
    }

    networking::Task serve(typename Net::Socket socket) {
        if constexpr (networking::secureTransport<Net>) {
            // The deadline and the server's shutdown cancel the handshake through this source.
            struct Forward {
                networking::ex::inplace_stop_source& source;
                void                                 operator()() noexcept {
                    source.request_stop();
                }
            };
            const auto                                                                       expired = std::make_shared<networking::ex::inplace_stop_source>();
            const auto                                                                       settled = std::make_shared<networking::ex::inplace_stop_source>();
            networking::ex::stop_callback_for_t<networking::ex::inplace_stop_token, Forward> shutdown(tasks.stopToken(), Forward{*expired});
            spawn(handshakeDeadline(expired, settled));
            struct Settle {
                networking::ex::inplace_stop_source& source;
                ~Settle() {
                    source.request_stop();
                }
            } settle{*settled};
            try {
                co_await networking::ex::stopped_as_error(
                    networking::ex::write_env(Net::Handshake(socket, acceptor), networking::ex::prop{networking::ex::get_stop_token, expired->get_token()}),
                    std::make_error_code(std::errc::timed_out));
            } catch (const std::system_error& error) {
                if (tasks.stopRequested())
                    co_return;  // interrupted by the server's shutdown, not a failed or expired handshake
                log::debug("TLS handshake failed ({}:{}): {}", error.code().category().name(), error.code().value(), error.what());
                co_return;
            } catch (const std::exception& error) {
                log::warn("TLS handshake failed: {}", error.what());
                co_return;
            }
        }
        std::array<char, Policy::receptionBufferSize> buffer;
        Exchange                                      exchange;
        for (;;) {
            exchange.persist = false;
            co_await serveExchange(socket, buffer, exchange);
            if (exchange.ended || !exchange.persist)
                break;
            ++exchange.answered;
        }
        if (exchange.ended) {
            // The peer left or the wait ran out: closing is a courtesy, and a connection already reset refuses it.
            if (exchange.answered && !tasks.stopRequested()) {
                try {
                    co_await closeResponse(socket);
                } catch (const std::exception& error) {
                    log::debug("Closing an idle connection failed: {}", error.what());
                }
            }
        } else if (!exchange.upgraded || tasks.stopRequested())
            co_await closeResponse(socket);  // a stopped server hands nothing over: its drain would never end
        else if (upgradeHandler)
            upgradeHandler(std::move(socket), exchange.space);
    }

    // Reads the headers of a request. The first one waits as long as the connection lasts; the following ones are
    // bounded by the idle timeout and counted among the idle connections.
    networking::Task receiveRequest(typename Net::Socket& socket, std::span<char> buffer, Request& request, std::string_view& rest, Exchange& exchange) {
        // `deadline` is the stop token of the reads: none for the first request, whose reads take the task's own.
        std::shared_ptr<networking::ex::inplace_stop_source> expired, settled;
        struct Forward {
            networking::ex::inplace_stop_source& source;
            void                                 operator()() noexcept {
                source.request_stop();
            }
        };
        std::optional<networking::ex::stop_callback_for_t<networking::ex::inplace_stop_token, Forward>> shutdown;
        struct Waiting {
            std::shared_ptr<networking::ex::inplace_stop_source> settled{};
            ~Waiting() {
                if (settled)
                    settled->request_stop();
            }
        } waiting;
        if (exchange.answered) {
            expired = std::make_shared<networking::ex::inplace_stop_source>();
            settled = std::make_shared<networking::ex::inplace_stop_source>();
            shutdown.emplace(tasks.stopToken(), Forward{*expired});
            waiting.settled = settled;
            spawn(expireAfter(keepAliveOptions.idleTimeout, expired, settled));
        }
        while (!request.completed()) {
            std::size_t received = 0;
            if (!expired)
                received = co_await Net::Receive(socket, Net::Buffer(buffer.data(), buffer.size()));
            else {
                try {
                    received = co_await networking::ex::stopped_as_error(
                        networking::ex::write_env(Net::Receive(socket, Net::Buffer(buffer.data(), buffer.size())),
                                                  networking::ex::prop{networking::ex::get_stop_token, expired->get_token()}),
                        std::make_error_code(std::errc::timed_out));
                } catch (const std::exception&) {
                    // An idle connection that expires, is stopped or fails ends without an answer.
                    exchange.ended = true;
                    co_return;
                }
            }
            if (received == 0) {  // the client closed the connection
                exchange.ended = true;
                co_return;
            }
            const char* end  = buffer.data() + received;
            const char* stop = request.consume(static_cast<const char*>(buffer.data()), end);
            if (request.completed())
                rest = std::string_view(stop, end);
        }
        exchange.slot.release();
    }

    // One request and its response.
    networking::Task serveExchange(typename Net::Socket& socket, std::span<char> buffer, Exchange& exchange) {
        UpgradeSpace& space = exchange.space;
        space               = {};  // nothing of the previous request of this connection: its space is not this one's
        Request                                                     request;
        std::optional<typename gzip::DecodeExecutor<Decode>::Lease> lease;
        std::unique_ptr<fs::File>                                   streamed;
        std::uint64_t                                               streamOffset = 0, streamLength = 0;
        bool                                                        head           = false;
        bool                                                        servicesTarget = false;
        bool                                                        persistent     = false;  // the request allows another one
        Response                                                    response;
        try {
            std::string_view rest;  // received after the headers, still in `buffer`: the start of a body
            co_await receiveRequest(socket, buffer, request, rest, exchange);
            if (exchange.ended)
                co_return;
            persistent = rest.empty() && allowsPersistence(request);
            std::shared_ptr<const RouteTable> spaceRoutes;
            std::string                       mountPrefix;  // the prefix of the mount of the request, if any
            std::string                       original;     // the target as it came, before a mount made it relative
            if (auto mounted = resolveMount(request)) {
                if (mounted->reply) {
                    log::info("Received request {} under a mount: answered by its resolver ({})",
                              request.getMethodName(),
                              static_cast<int>(mounted->reply->status));
                    co_await sendReply(socket, request.method == Request::Method::Head, std::move(*mounted->reply), persistent, exchange);
                    co_return;
                }
                space       = UpgradeSpace{std::move(mounted->space), std::move(mounted->target), {}};
                mountPrefix = std::move(mounted->prefix);
                spaceRoutes = std::move(mounted->routes);
                original    = std::exchange(request.uri, std::move(mounted->uri));
            }
            if (request.isUpgradeRequest("websocket")) {
                // The upgrade is accepted where a file would be served, and refused as a file request is otherwise.
                auto target = routing::splitTarget(request.uri);
                if (!target)
                    throw BadRequestException();
                space.requestPath = std::move(target->first);
            }
            auto match = matchRoute(request, spaceRoutes.get(), !mountPrefix.empty());
            // Under a mount, the logs show the whole path as it came, the mount's segment and the secret segments masked; a
            // secret prefix covers it as the server read it and as the space reads it. The query may quote a URL: never shown.
            const auto shown = [&](std::string_view path) {
                return mountPrefix.empty() ? secrets->logged(path) : secrets->logged(space.path + std::string(path.substr(1)), mountPrefix);
            };
            const bool covered = secrets->masked(request.uri) || (!mountPrefix.empty() && secrets->masked(original));
            // An error message may quote the path as the handler or the provider saw it, or what it captured: under a mount,
            // the space's segment, which is always secret. Its text is then never logged.
            const bool quietErrors = covered || !mountPrefix.empty();
            if (match && match->route->secretPath)
                log::info("Received request {} on {}...", request.getMethodName(), shown(match->route->prefix));  // the rest is a secret
            else if (routing::mentionsServices(request.uri))
                log::info("Received request {} on a services path (not logged)", request.getMethodName());
            else
                log::info("Received request {} on {}",
                          request.getMethodName(),
                          mountPrefix.empty() ? secrets->logged(request.uri) : secrets->logged(original, mountPrefix));
            if (match) {
                const bool secret = match->route->secretPath || quietErrors;
                auto       label  = shown(match->route->prefix);
                co_await serveRoute(socket, std::move(request), std::move(*match), rest, buffer, std::move(label), secret, exchange);
                co_return;
            }
            head                 = request.method == Request::Method::Head;
            const bool quietPath = routing::mentionsServices(request.uri) || covered;  // before the request is moved away
            servicesTarget       = quietPath || quietErrors;
            auto prepared        = requestHandler.prepareRequest(std::move(request), quietPath);
            if (prepared.needsDecode) {
                lease.emplace(co_await networking::ex::continues_on(decodeExecutor.submit(std::move(prepared.response.content), prepared.limit, prepared.head),
                                                                    Net::Scheduler(socket)));
                response = requestHandler.finish(std::move(prepared), *lease);
            } else {
                if (prepared.identityFallback && prepared.response.statusCode == Response::ok) {
                    lease.emplace(decodeExecutor.reserveResponse(prepared.response.content.capacity()));
                    if (!*lease) {
                        prepared.response = Response::getStatusResponse(Response::serviceUnavailable);
                        prepared.response.headers.emplace_back("Vary", "Accept-Encoding");
                    }
                }
                if (prepared.response.statusCode == Response::ok || prepared.response.statusCode == Response::partialContent) {
                    streamOffset = prepared.offset;
                    streamLength = prepared.length;
                    streamed     = std::move(prepared.file);
                }
                response = std::move(prepared.response);
            }
            log::info("  responding http {}", static_cast<int>(response.statusCode));
        } catch (const BadRequestException&) {
            response = Response::getStatusResponse(Response::badRequest);
        } catch (const std::bad_alloc&) {
            response = Response::getStatusResponse(Response::serviceUnavailable);
            response.headers.emplace_back("Vary", "Accept-Encoding");
        } catch (const std::exception& error) {
            if (servicesTarget)
                log::warn("HTTP asset request on a services path failed (the error is not logged)");
            else
                log::warn("HTTP asset request failed: {}", error.what());
            response = Response::getStatusResponse(Response::internalServerError);
        } catch (...) {
            log::warn("HTTP asset request failed with an exception which is not a std::exception");
            response = Response::getStatusResponse(Response::internalServerError);
        }
        if (head)
            response.content.clear();  // an error page keeps its Content-Length; HEAD never has a body
        addDeploymentHeaders(response);
        exchange.upgraded = response.statusCode == Response::switchingProtocols;
        decidePersistence(response, persistent && !exchange.upgraded, exchange);
        co_await Net::Send(socket, response.toBuffers<Net>());
        if (streamed) {
            bool complete = false;
            co_await streamBody(
                fileWorker,
                socket,
                [&file = *streamed, offset = streamOffset, remaining = streamLength, positioned = streamOffset == 0](std::span<char> out) mutable {
                    if (!positioned) {
                        if (!file.seek(offset))
                            throw std::runtime_error("The file cannot seek");
                        positioned = true;
                    }
                    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(out.size(), remaining));
                    if (count == 0)
                        return std::size_t{0};
                    const auto read = file.read(out.first(count));
                    remaining      -= read;
                    return read;
                },
                streamLength,
                "File response",
                servicesTarget,
                &complete);
            exchange.persist = exchange.persist && complete;
        }
    }
};

}  // namespace webfront::http
