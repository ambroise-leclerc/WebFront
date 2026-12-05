// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2022-02-04
//
// WebFront — core
// Role: A functor that invokes a corresponding JavaScript function, fire-and-forget or returning a std::future.
// Thread: worker-safe | Alloc: unrestricted
// LLM: public API; the untyped form is fire-and-forget, the typed form returns a future

#pragma once
#include "http/WebSocket.hpp"
#include "Introspection.hpp"
#include "tooling/HexDump.hpp"
#include "weblink/CallFrame.hpp"
#include "weblink/WebLink.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace webfront {

namespace detail {
struct IgnoreJsResult { };
}  // namespace detail

template <typename WebFront, typename Result = detail::IgnoreJsResult>
class JsFunction {
public:
    JsFunction(std::string_view functionName, WebFront& wf, WebLinkId linkId, WebLinkGeneration connectionGeneration)
        : name(functionName), webFront(wf), webLinkId(linkId), generation(connectionGeneration) {
        if constexpr (requires { wf.callTimeout(); })
            delay = wf.callTimeout();
    }

    /// The calls of a typed function fail with `webfront.timeout` when the browser has not answered within `limit`
    /// (zero: no delay), instead of the delay of WebFrontConfig::callTimeout.
    [[nodiscard]] JsFunction timeout(std::chrono::milliseconds limit) const {
        static_assert(!std::is_same_v<Result, detail::IgnoreJsResult>, "A call that ignores its result has no delay: use jsFunction<R>");
        auto bounded = *this;
        if constexpr (requires { WebFront::checkedCallDelay(limit); })
            static_cast<void>(WebFront::checkedCallDelay(limit));
        bounded.delay = limit;
        return bounded;
    }

    auto operator()(auto&&... ts) {
        msg::FunctionCall<typename WebFront::BufferPolicy> command;
        auto                                               frame = detail::encodeCall<typename WebFront::Net>(command, name, std::forward<decltype(ts)>(ts)...);

        // A browser whose connection closed is gone: a call to it is dropped, and a typed call fails.
        // The link is shared while used: a release on the server thread cannot destroy it meanwhile.
        const auto link = webFront.findLink(webLinkId, generation);
        // Counted for the inspectors while the developer environment is mounted (ADR-027, section 7); null otherwise.
        std::shared_ptr<inspect::JsCallCounter> counter;
        if constexpr (requires { webFront.jsCallCounter(name); })
            counter = webFront.jsCallCounter(name);
        if (counter)
            counter->called();
        if constexpr (std::is_same_v<Result, detail::IgnoreJsResult>) {
            if (link)
                link->sendFrame(std::move(frame));
        } else {
            if (!link) {
                if (counter)
                    counter->failed();
                std::promise<Result> closed;
                closed.set_exception(std::make_exception_ptr(detail::disconnectedError()));
                return closed.get_future();
            }
            auto [callId, result] = link->template expectResult<Result>(std::move(counter));
            command.setCallId(callId);
            if (callId != 0) {
                link->sendFrame(std::move(frame));
                if constexpr (requires { webFront.armCallDeadline(link->pendingResults(), callId, delay); })
                    webFront.armCallDeadline(link->pendingResults(), callId, delay);
            }
            // Structured bindings are not implicitly movable on return, so a move-only future would be
            // copied here. Newer libc++ accepts it; Apple Clang rejects it outright.
            return std::move(result);
        }
    }

private:
    std::string               name;
    WebFront&                 webFront;
    WebLinkId                 webLinkId;
    WebLinkGeneration         generation;
    std::chrono::milliseconds delay{0};
};

}  // namespace webfront
