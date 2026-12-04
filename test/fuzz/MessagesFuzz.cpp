// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-10-18
//
// WebFront — tests/fuzz
// Role: libFuzzer entry point of the bridge message decoder.
// Thread: worker-safe | Alloc: unrestricted
// LLM: fuzz entry point; the decoder must reject malformed frames (ADR-003)

#include <webfront/weblink/Messages.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <forward_list>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <span>
#include <stack>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_set>
#include <variant>
#include <vector>

namespace {
template <typename T>
void decode(std::span<const std::byte> bytes) {
    T value{};
    try {
        webfront::msg::FunctionCall<>::decodeParameter(value, bytes);
    } catch (const std::runtime_error&) {
        // Truncation, unsupported types and mismatches are expected parser results.
    }
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const auto bytes = std::as_bytes(std::span(data, size));
    using namespace webfront::msg;
    try {
        if (!bytes.empty()) {
            switch (static_cast<Command>(bytes.front())) {
                case Command::handshake:
                    (void)Handshake::castFromRawData(bytes)->getEndian();
                    break;
                case Command::callFunction:
                    (void)FunctionCall<>::castFromRawData(bytes)->getFunctionName();
                    break;
                case Command::functionReturn:
                    (void)FunctionReturn<>::castFromRawData(bytes)->payload();
                    break;
                default:
                    break;
            }
        }
    } catch (const std::runtime_error&) { }
    // Try every owning result family, including mismatches; no recursive untrusted types.
    decode<bool>(bytes);
    decode<std::int8_t>(bytes);
    decode<std::uint8_t>(bytes);
    decode<std::int16_t>(bytes);
    decode<std::uint16_t>(bytes);
    decode<std::int32_t>(bytes);
    decode<std::uint32_t>(bytes);
    decode<std::int64_t>(bytes);
    decode<std::uint64_t>(bytes);
    decode<float>(bytes);
    decode<double>(bytes);
    decode<std::string>(bytes);
    decode<std::tuple<bool, std::string, double>>(bytes);
    decode<std::vector<std::uint8_t>>(bytes);
    decode<std::vector<std::int8_t>>(bytes);
    decode<std::vector<std::uint16_t>>(bytes);
    decode<std::vector<std::int16_t>>(bytes);
    decode<std::vector<std::uint32_t>>(bytes);
    decode<std::vector<std::int32_t>>(bytes);
    decode<std::vector<std::uint64_t>>(bytes);
    decode<std::vector<std::int64_t>>(bytes);
    decode<std::vector<float>>(bytes);
    decode<std::vector<double>>(bytes);
    decode<std::array<std::uint8_t, 3>>(bytes);
    // The containers of the standard library (#757): nested lists, maps, sets, absent values and discriminated unions.
    decode<std::vector<std::string>>(bytes);
    decode<std::vector<std::vector<std::string>>>(bytes);
    decode<std::vector<std::optional<double>>>(bytes);
    decode<std::vector<bool>>(bytes);
    decode<std::deque<std::int32_t>>(bytes);
    decode<std::forward_list<std::string>>(bytes);
    decode<std::set<std::string>>(bytes);
    decode<std::unordered_set<std::int32_t>>(bytes);
    decode<std::map<std::string, std::vector<std::optional<double>>>>(bytes);
    decode<std::multimap<std::int32_t, std::string>>(bytes);
    decode<std::array<std::string, 2>>(bytes);
    decode<std::optional<std::string>>(bytes);
    decode<std::variant<std::monostate, double, std::string, std::vector<std::string>>>(bytes);
    decode<std::expected<std::vector<std::int32_t>, std::string>>(bytes);
    decode<std::expected<void, std::string>>(bytes);
    decode<std::priority_queue<std::int32_t>>(bytes);
    decode<std::stack<std::string>>(bytes);
    return 0;
}
