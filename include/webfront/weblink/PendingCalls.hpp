// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-10-18
//
// WebFront — weblink
// Role: Shared correlation state for future and sender based browser calls.
// Thread: bridge-io | Alloc: unrestricted
// LLM: internal; completion may arrive from the io_context thread, error mapping lives here

#pragma once
#include "../BridgeError.hpp"
#include "Messages.hpp"

#include <cstddef>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace webfront::detail {

/// The error reported when the browser connection closed before a call completed.
inline BridgeError disconnectedError(const std::string& message = "Browser connection closed") {
    return detail::makeBridgeError(bridge_code::disconnected, message);
}

template <http::BuffersPolicyType Policy>
void checkReturnException(const msg::FunctionReturn<Policy>& result, std::span<const std::byte> payload) {
    if (result.getParametersCount() != 1)
        return;
    if (payload.empty())
        return;
    if (static_cast<msg::CodedType>(payload.front()) != msg::CodedType::exception)
        return;
    std::string code, message;
    msg::FunctionReturn<Policy>::decodeException(code, message, payload);
    if (!payload.empty())
        throw std::runtime_error("Malformed exception return payload");
    throw detail::makeBridgeError(code, message);
}

template <http::BuffersPolicyType Policy>
void decodeVoidReturn(const msg::FunctionReturn<Policy>& result, std::span<const std::byte> payload) {
    if (result.getParametersCount() != 0 || !payload.empty())
        throw std::runtime_error("Malformed void return message");
}

template <typename Result, http::BuffersPolicyType Policy>
Result decodeValueReturn(const msg::FunctionReturn<Policy>& result, std::span<const std::byte> payload) {
    if (result.getParametersCount() != 1)
        throw std::runtime_error("Malformed function return message");
    Result value{};
    result.decodeParameter(value, payload);
    if (!payload.empty())
        throw std::runtime_error("Function return contains trailing data");
    return value;
}

/// The result of a browser call. A rejection of the browser is a BridgeError with its code; a return that cannot be
/// decoded as the expected type is a BridgeError with the `webfront.malformed` code.
template <typename Result, http::BuffersPolicyType Policy>
Result decodeReturn(const msg::FunctionReturn<Policy>& result) {
    try {
        auto payload = result.payload();
        checkReturnException(result, payload);
        if constexpr (std::is_void_v<Result>)
            return decodeVoidReturn(result, payload);
        else
            return decodeValueReturn<Result>(result, payload);
    } catch (const BridgeError&) {
        throw;
    } catch (const std::exception& error) {
        throw detail::makeBridgeError(bridge_code::malformed, error.what());
    }
}

template <http::BuffersPolicyType Policy>
class PendingCalls {
public:
    struct Call {
        std::function<void(const msg::FunctionReturn<Policy>&)> complete;
        std::function<void(std::exception_ptr)>                 reject;
        const void*                                             owner{};
        std::function<void()>                                   disarm{};  // stops what would expire the call
    };

    /// Identifiers are given from 1 to `last`, then again from 1. A smaller `last` lets a test reach the wrap.
    explicit PendingCalls(msg::CallId last = std::numeric_limits<msg::CallId>::max()) noexcept : lastId(last) { }

    msg::CallId add(Call call) {
        std::lock_guard lock(mutex);
        if (closed)
            throw disconnectedError();
        for (std::size_t attempts = 0; attempts < lastId; ++attempts) {
            const auto candidate = takeNextId();
            if (pending.contains(candidate))
                continue;
            pending.emplace(candidate, std::move(call));
            return candidate;
        }
        throw std::runtime_error("Too many outstanding WebFront calls");
    }

    // Retain only the ID until the browser's late reply arrives. Reusing it earlier
    // could complete a different call after the correlation counter wraps.
    void cancel(msg::CallId id, const void* owner = nullptr) {
        Call released;  // destroyed, and disarmed, outside the lock
        {
            std::lock_guard lock(mutex);
            if (auto found = pending.find(id); found != pending.end() && found->second.owner == owner)
                released = std::exchange(found->second, {});
        }
        if (released.disarm)
            released.disarm();
    }

    /// Gives a pending call the way to stop its delay, run once when the call ends otherwise; at once when it already did.
    void arm(msg::CallId id, std::function<void()> disarm) {
        {
            std::lock_guard lock(mutex);
            if (auto found = pending.find(id); found != pending.end() && found->second.reject) {
                found->second.disarm = std::move(disarm);
                return;
            }
        }
        disarm();
    }

    /// The delay of a call passed: it fails with `error`, and its identifier is kept as a cancelled one's is.
    void expire(msg::CallId id, std::exception_ptr error) {
        Call expired;
        {
            std::lock_guard lock(mutex);
            if (auto found = pending.find(id); found != pending.end() && found->second.reject)
                expired = std::exchange(found->second, {});
        }
        if (expired.reject)
            expired.reject(std::move(error));
    }

    bool complete(const msg::FunctionReturn<Policy>& result) {
        Call call;
        {
            std::lock_guard lock(mutex);
            auto            found = pending.find(result.getCallId());
            if (found == pending.end())
                return false;
            call = std::move(found->second);
            pending.erase(found);
        }
        if (call.disarm)
            call.disarm();
        if (call.complete)
            call.complete(result);
        return true;
    }

    void close(std::exception_ptr error) {
        std::map<msg::CallId, Call> calls;
        {
            std::lock_guard lock(mutex);
            closed = true;
            calls.swap(pending);
        }
        for (auto& [id, call] : calls) {
            static_cast<void>(id);
            if (call.disarm)
                call.disarm();
            if (call.reject)
                call.reject(error);
        }
    }

    /// The calls whose result the browser has not returned yet (a cancelled call counts until its late reply).
    [[nodiscard]] std::size_t size() const {
        std::lock_guard lock(mutex);
        return pending.size();
    }

private:
    // The wire reserves zero for calls without a result, including at counter wrap.
    msg::CallId takeNextId() noexcept {
        const auto candidate = nextCallId;
        nextCallId           = candidate == lastId ? 1 : candidate + 1;
        return candidate;
    }

    const msg::CallId           lastId;
    mutable std::mutex          mutex;
    std::map<msg::CallId, Call> pending;
    msg::CallId                 nextCallId{1};
    bool                        closed{};
};
}  // namespace webfront::detail
