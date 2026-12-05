// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-04
//
// WebFront — core
// Role: Typed streams from C++ to the page: what a callback returns to send a sequence of values.
// Thread: bridge-io | Alloc: unrestricted
// LLM: public API; write() waits for the connection (back-pressure), publish() keeps only the latest value

#pragma once
#include "Task.hpp"

#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>

namespace webfront {

/** @brief Where the producer of a Stream<T> sends its values. Valid while the producer runs; await each of its calls.
 * Both complete stopped, ending the producer, once the page left the stream or its connection closed. */
template <typename T>
class StreamWriter {
public:
    using Send = std::function<ResultTask<void>(T)>;

    StreamWriter(Send ordered, Send coalesced) : writeValue(std::move(ordered)), publishValue(std::move(coalesced)) { }

    /// Sends `value` after those already written, then waits until the connection has at most Stream<T>::window frames
    /// awaiting the network (0: until it left): a slow page suspends the producer.
    [[nodiscard]] ResultTask<void> write(T value) const {
        return writeValue(std::move(value));
    }

    /// Sends a state: when the previous one still awaits the network, `value` takes its place. Does not wait for the
    /// network: a producer that only publishes must suspend on its own.
    [[nodiscard]] ResultTask<void> publish(T value) const {
        return publishValue(std::move(value));
    }

private:
    Send writeValue;
    Send publishValue;
};

/** @brief The result of a `cppFunction` callback that sends a sequence of `T`, which the page reads with
 * `for await (const value of webFront.cppStream(name)(...))`. The stream ends when `produce` returns, and fails with
 * what it throws (a BridgeError keeps its code). `produce` runs on the server context and lives until it ends. */
template <typename T>
struct Stream {
    using value_type = T;
    std::function<ResultTask<void>(StreamWriter<T>)> produce;
    std::size_t                                      window = 16;
};

namespace detail {
template <typename R>
struct is_stream : std::false_type { };
template <typename T>
struct is_stream<Stream<T>> : std::true_type { };
}  // namespace detail

}  // namespace webfront
