// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-10-18
//
// WebFront — core
// Role: Lazy, cancellable C++ to browser calls using C++26 sender completions.
// Thread: worker-safe | Alloc: unrestricted
// LLM: internal; cancellation is local, a late reply is discarded; see docs/ASYNC_EXECUTION.md

#pragma once
#include "http/WebSocket.hpp"
#include "Introspection.hpp"
#include "weblink/CallFrame.hpp"
#include "weblink/PendingCalls.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace webfront::detail {
namespace ex = networking::ex;

template <typename R>
struct CallCompletions {
    using type = ex::completion_signatures<ex::set_value_t(R), ex::set_error_t(std::exception_ptr), ex::set_stopped_t()>;
};
template <>
struct CallCompletions<void> {
    using type = ex::completion_signatures<ex::set_value_t(), ex::set_error_t(std::exception_ptr), ex::set_stopped_t()>;
};

template <typename Net, http::BuffersPolicyType Policy, typename R>
class BrowserCallSender {
    using Registry = PendingCalls<Policy>;
    using Socket   = websocket::WebSocket<Net, Policy>;
    std::weak_ptr<Registry>                pending;
    std::weak_ptr<Socket>                  socket;
    std::vector<std::byte>                 payload;
    std::shared_ptr<inspect::JsCallSource> counters;  // where the inspectors' count of this function is found, or null
    std::string                            name;

public:
    /// Starts the delay of a call once it is sent; empty for a call without one.
    using Deadline = std::function<void(const std::weak_ptr<Registry>&, msg::CallId)>;

private:
    Deadline deadline;

    template <typename Receiver>
    struct State : std::enable_shared_from_this<State<Receiver>> {
        using Token = ex::stop_token_of_t<ex::env_of_t<Receiver>>;
        struct OnStop {
            std::weak_ptr<State> state;
            void                 operator()() noexcept {
                if (auto shared = state.lock())
                    shared->finish(Outcome::stopped);
            }
        };
        enum class Outcome { pending, value, error, stopped };
        Receiver                                                                receiver;
        std::weak_ptr<Registry>                                                 pending;
        std::weak_ptr<Socket>                                                   socket;
        std::vector<std::byte>                                                  payload;
        std::mutex                                                              mutex;
        bool                                                                    starting{true};
        Outcome                                                                 outcome{Outcome::pending};
        std::optional<std::conditional_t<std::is_void_v<R>, std::monostate, R>> value;
        std::exception_ptr                                                      error;
        msg::CallId                                                             id{};
        std::optional<ex::stop_callback_for_t<Token, OnStop>>                   stopCallback;
        std::shared_ptr<inspect::JsCallSource>                                  counters;
        std::string                                                             name;
        std::shared_ptr<inspect::JsCallCounter>                                 counter;
        Deadline                                                                deadline;

        State(Receiver                               r,
              std::weak_ptr<Registry>                calls,
              std::weak_ptr<Socket>                  ws,
              std::vector<std::byte>                 data,
              std::shared_ptr<inspect::JsCallSource> source,
              std::string                            function,
              Deadline                               limit)
            : receiver(std::move(r)),
              pending(std::move(calls)),
              socket(std::move(ws)),
              payload(std::move(data)),
              counters(std::move(source)),
              name(std::move(function)),
              deadline(std::move(limit)) { }

        void start() noexcept {
            // A call is made when its sender starts, not when it is built: the counter is looked for now, so that a sender
            // built before the developer environment was mounted counts the calls it starts afterwards.
            try {
                if (counters)
                    counter = counters->counter(name);
            } catch (...) { }  // without memory for a counter, the call is made and not counted
            if (counter)
                counter->called();
            // Completion is deferred until callback construction and dispatch are finished:
            // registering a previously stopped token may invoke OnStop inline.
            try {
                stopCallback.emplace(ex::get_stop_token(ex::get_env(receiver)), OnStop{this->weak_from_this()});
                registerCall();
                dispatch();
                if (deadline && id != 0)
                    deadline(pending, id);
            } catch (...) {
                finish(Outcome::error, std::current_exception());
            }
            bool ready{};
            {
                std::lock_guard lock(mutex);
                starting = false;
                ready    = outcome != Outcome::pending;
            }
            if (ready)
                deliver();
        }

        void registerCall() {
            std::lock_guard lock(mutex);
            if (outcome != Outcome::pending)
                return;
            auto calls = pending.lock();
            if (!calls)
                throw disconnectedError();
            auto self = this->shared_from_this();
            id        = calls->add({.complete =
                                        [self](const msg::FunctionReturn<Policy>& result) {
                                     self->complete(result);
                                        },
                                    .reject =
                                        [self](std::exception_ptr e) {
                                     self->finish(Outcome::error, std::move(e));
                                        },
                                    .owner = this});
        }

        void dispatch() {
            {
                std::lock_guard lock(mutex);
                if (outcome != Outcome::pending)
                    return;
            }
            if (id == 0)
                return;
            std::memcpy(payload.data() + offsetof(msg::FunctionCallHeader<msg::Command::callFunction>, callId), &id, sizeof(id));
            auto ws = socket.lock();
            if (!ws)
                throw disconnectedError();
            ws->write(websocket::Frame<Net>{std::span<const std::byte>(payload)});
        }

        void complete(const msg::FunctionReturn<Policy>& result) noexcept {
            try {
                if constexpr (std::is_void_v<R>) {
                    decodeReturn<void>(result);
                    finish(Outcome::value);
                } else {
                    auto decoded = decodeReturn<R>(result);
                    bool ready{};
                    {
                        std::lock_guard lock(mutex);
                        if (outcome != Outcome::pending)
                            return;
                        value.emplace(std::move(decoded));
                        outcome = Outcome::value;
                        ready   = !starting;
                    }
                    if (ready)
                        deliver();
                }
            } catch (...) {
                finish(Outcome::error, std::current_exception());
            }
        }

        void finish(Outcome completion, std::exception_ptr failure = {}) noexcept {
            bool ready{};
            {
                std::lock_guard lock(mutex);
                if (outcome != Outcome::pending)
                    return;
                outcome = completion;
                error   = std::move(failure);
                ready   = !starting;
            }
            if (ready)
                deliver();
        }

        void discardPending() noexcept {
            if (auto calls = pending.lock())
                calls->cancel(id, this);
        }

        void deliverValue() noexcept {
            if constexpr (std::is_void_v<R>)
                ex::set_value(std::move(receiver));
            else
                ex::set_value(std::move(receiver), std::move(*value));
        }

        void deliver() noexcept {
            // Exactly one completion won under mutex. Unregister outside that mutex:
            // another thread's stop callback may be waiting to inspect the winner.
            if (outcome != Outcome::value)
                discardPending();
            stopCallback.reset();
            switch (outcome) {
                case Outcome::value:
                    deliverValue();
                    break;
                case Outcome::error:
                    if (counter)
                        counter->failed();
                    ex::set_error(std::move(receiver), std::move(error));
                    break;
                case Outcome::stopped:
                    ex::set_stopped(std::move(receiver));
                    break;
                case Outcome::pending:
                    std::terminate();
            }
        }
    };

    template <typename Receiver>
    class Operation {
        std::shared_ptr<State<Receiver>> state;

    public:
        using operation_state_concept = ex::operation_state_tag;
        explicit Operation(std::shared_ptr<State<Receiver>> value) : state(std::move(value)) { }
        Operation(const Operation&)            = delete;
        Operation(Operation&&)                 = delete;
        Operation& operator=(const Operation&) = delete;
        Operation& operator=(Operation&&)      = delete;
        void       start() noexcept {
            auto keepAlive = state;  // receiver completion may destroy this operation inline
            keepAlive->start();
        }
    };

public:
    using sender_concept        = ex::sender_tag;
    using completion_signatures = typename CallCompletions<R>::type;

    BrowserCallSender(std::weak_ptr<Registry>                calls,
                      std::weak_ptr<Socket>                  ws,
                      std::vector<std::byte>                 data,
                      std::shared_ptr<inspect::JsCallSource> source   = {},
                      std::string                            function = {},
                      Deadline                               limit    = {})
        : pending(std::move(calls)),
          socket(std::move(ws)),
          payload(std::move(data)),
          counters(std::move(source)),
          name(std::move(function)),
          deadline(std::move(limit)) { }

    template <typename Receiver>
    auto connect(Receiver receiver) && {
        return Operation<Receiver>{std::make_shared<State<Receiver>>(std::move(receiver),
                                                                     pending,
                                                                     socket,
                                                                     std::move(payload),
                                                                     std::move(counters),
                                                                     std::move(name),
                                                                     std::move(deadline))};
    }
    template <typename Receiver>
    auto connect(Receiver receiver) const& {
        return Operation<Receiver>{std::make_shared<State<Receiver>>(std::move(receiver), pending, socket, payload, counters, name, deadline)};
    }
};
}  // namespace webfront::detail

namespace webfront {
/** @brief Encodes owned arguments now; each connected sender dispatches only when started. */
template <typename WebFront, typename R = void>
class JsFunctionSender {
    using Net    = typename WebFront::Net;
    using Policy = typename WebFront::BufferPolicy;
    std::string                                      name;
    std::weak_ptr<detail::PendingCalls<Policy>>      pending;
    std::weak_ptr<websocket::WebSocket<Net, Policy>> socket;
    std::shared_ptr<inspect::JsCallSource>           counters;

    WebFront*                 app;
    std::chrono::milliseconds delay{0};

public:
    /// The connection of a browser that is gone leaves the references empty: started calls report an error.
    JsFunctionSender(std::string_view functionName, WebFront& wf, WebLinkId id, WebLinkGeneration generation) : name(functionName), app(&wf) {
        if constexpr (requires { wf.callTimeout(); })
            delay = wf.callTimeout();
        if constexpr (requires { wf.jsCallSource(); })
            counters = wf.jsCallSource();
        if (const auto link = wf.findLink(id, generation)) {
            pending = link->pendingResults();
            socket  = link->socket();
        }
    }

    /// Calls fail with `webfront.timeout` when the browser has not answered within `limit` of their start (zero: no
    /// delay), instead of the delay of WebFrontConfig::callTimeout.
    [[nodiscard]] JsFunctionSender timeout(std::chrono::milliseconds limit) const {
        auto bounded = *this;
        if constexpr (requires { WebFront::checkedCallDelay(limit); })
            static_cast<void>(WebFront::checkedCallDelay(limit));
        bounded.delay = limit;
        return bounded;
    }

    auto operator()(auto&&... arguments) const {
        msg::FunctionCall<Policy> command;
        const auto                frame = detail::encodeCall<Net>(command, name, std::forward<decltype(arguments)>(arguments)...);
        std::vector<std::byte>    payload;
        payload.reserve(frame.size());
        auto buffers = frame.toBuffers();
        for (std::size_t i = 1; i < buffers.size(); ++i) {
            const auto* data = static_cast<const std::byte*>(buffers[i].data());
            payload.insert(payload.end(), data, data + buffers[i].size());
        }
        typename detail::BrowserCallSender<Net, Policy, R>::Deadline deadline;
        if constexpr (requires(WebFront& wf) { wf.armCallDeadline(pending, msg::CallId{}, delay); })
            if (delay > std::chrono::milliseconds::zero())
                deadline = [wf = app, limit = delay](const std::weak_ptr<detail::PendingCalls<Policy>>& calls, msg::CallId id) {
                    wf->armCallDeadline(calls, id, limit);
                };
        return detail::BrowserCallSender<Net, Policy, R>{pending, socket, std::move(payload), counters, name, std::move(deadline)};
    }
};
}  // namespace webfront
