// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2022-02-13
//
// WebFront — weblink
// Role: Messages exchanged between WebFront clients and the server: binary encoding and decoding of values and commands.
// Thread: bridge-io | Alloc: unrestricted
// LLM: bridge wire format; evolve together with WebFront.js and add unit and browser tests

#pragma once

#include "../BridgeError.hpp"
#include "../http/BuffersPolicy.hpp"
#include "Structs.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace webfront::msg {

using CallId = std::uint32_t;

enum class JSEndian : uint8_t { little = 0, big = 1, mixed = little + big };
enum class TxtOpcode : uint8_t { debugLog, injectScript };

enum class Command : uint8_t {
    handshake,
    ack,
    textCommand,
    callFunction,    // 1:Command  1:ParamsCount 2:Reserved  4:CallId  4:ParamsDataSize
    functionReturn,  // 1:Command  1:ParamsCount 2:Reserved  4:CallId  4:ParamsDataSize
    domBatch,        // version 1, uint32 little-endian batch id, bounded DOM operation stream
    cancelCall,      // the header of a call with no parameter and no payload: the browser abandons the call of that CallId
    streamItem,      // laid out as functionReturn: one value of the stream that answers CallId, whose functionReturn ends it
};

enum class CodedType : uint8_t {
    undefined,
    booleanTrue,   // opcode if boolean is true
    booleanFalse,  // opcode if boolean is false
    number,        // opcode + 8 bytes IEEE754 floating point number
    smallString,   // opcode + 1 byte size
    string,        // opcode + 2 bytes size
    exception,     // opcode + 1 byte code size + code + 2 bytes message size + message
    smallArrayU8,  // opcode + 1 byte size,
    arrayU8,       // opcode + 4 bytes size,
    array8,        // opcode + 4 bytes size,
    arrayU16,      // opcode + 4 bytes size,
    array16,       // opcode + 4 bytes size,
    arrayU32,      // opcode + 4 bytes size,
    array32,       // opcode + 4 bytes size,
    arrayU64,      // opcode + 4 bytes size,
    array64,       // opcode + 4 bytes size,
    arrayFloat,    // opcode + 4 bytes size,
    arrayDouble,   // opcode + 4 bytes size,
    tuple,         // opcode + 1 byte for number of parameters which constitute the tuple
    longString,    // opcode + 4 bytes size: strings of 65536 bytes or more
    list,          // opcode + 4 bytes element count, then that many values of one shape
};

inline std::string_view toString(CodedType t) {
    switch (t) {
        case CodedType::booleanTrue:
            return "boolean (true)";
        case CodedType::booleanFalse:
            return "boolean (false)";
        case CodedType::number:
            return "number";
        case CodedType::smallString:
            return "smallString";
        case CodedType::string:
            return "string";
        case CodedType::exception:
            return "exception";
        case CodedType::smallArrayU8:
            return "smallArrayU8";
        case CodedType::arrayU8:
            return "arrayU8";
        case CodedType::array8:
            return "array8";
        case CodedType::arrayU16:
            return "arrayU16";
        case CodedType::array16:
            return "array16";
        case CodedType::arrayU32:
            return "arrayU32";
        case CodedType::array32:
            return "array32";
        case CodedType::arrayU64:
            return "arrayU64";
        case CodedType::array64:
            return "array64";
        case CodedType::arrayFloat:
            return "arrayFloat";
        case CodedType::arrayDouble:
            return "arrayDouble";
        case CodedType::tuple:
            return "tuple";
        case CodedType::longString:
            return "longString";
        case CodedType::list:
            return "list";
        default:
            return "undefined";
    }
}

template <typename _Tp, typename dummy = void>
struct is_printable : std::false_type { };

template <typename T>
struct is_printable<T, std::void_t<decltype(std::cout << std::declval<T>())>> : std::true_type { };

template <typename T, typename U>
inline constexpr bool is_printable_v = is_printable<T, U>::value;

template <typename>
struct is_tuple : std::false_type { };

template <typename... T>
struct is_tuple<std::tuple<T...>> : std::true_type { };

template <typename T>
inline constexpr bool is_tuple_v = is_tuple<T>::value;

template <typename T>
struct is_pair : std::false_type { };
template <typename A, typename B>
struct is_pair<std::pair<A, B>> : std::true_type { };
template <typename T>
inline constexpr bool is_pair_v = is_pair<std::remove_cvref_t<T>>::value;

template <typename T>
struct is_optional : std::false_type { };
template <typename T>
struct is_optional<std::optional<T>> : std::true_type { };
template <typename T>
inline constexpr bool is_optional_v = is_optional<std::remove_cvref_t<T>>::value;

template <typename T>
struct is_variant : std::false_type { };
template <typename... T>
struct is_variant<std::variant<T...>> : std::true_type { };
template <typename T>
inline constexpr bool is_variant_v = is_variant<std::remove_cvref_t<T>>::value;

template <typename T>
struct is_expected : std::false_type { };
template <typename T, typename E>
struct is_expected<std::expected<T, E>> : std::true_type { };
template <typename T>
inline constexpr bool is_expected_v = is_expected<std::remove_cvref_t<T>>::value;

template <typename T>
inline constexpr bool is_character_v = std::is_same_v<std::remove_cv_t<T>, char> || std::is_same_v<std::remove_cv_t<T>, wchar_t>
                                       || std::is_same_v<std::remove_cv_t<T>, char8_t> || std::is_same_v<std::remove_cv_t<T>, char16_t>
                                       || std::is_same_v<std::remove_cv_t<T>, char32_t>;

template <typename T>
struct is_bitset : std::false_type { };

template <std::size_t N>
struct is_bitset<std::bitset<N>> : std::true_type { };

template <typename T>
inline constexpr bool is_bitset_v = is_bitset<std::remove_cvref_t<T>>::value;

/// The element of a typed array: an integer of 8 to 64 bits (neither bool nor a character type) or a float or a double.
/// Its wire code follows its size and signedness, so `long` or `std::size_t` travel like the fixed-width type of their size.
template <typename T, bool = std::is_arithmetic_v<T>>
struct is_numeric_array_element : std::false_type { };
template <typename T>
struct is_numeric_array_element<T, true>
    : std::bool_constant<(std::is_integral_v<T> && !std::is_same_v<std::remove_cv_t<T>, bool> && !is_character_v<T> && sizeof(T) <= 8)
                         || std::is_same_v<std::remove_cv_t<T>, float> || std::is_same_v<std::remove_cv_t<T>, double>> { };
template <typename T>
inline constexpr bool is_numeric_array_element_v = is_numeric_array_element<T>::value;

template <typename T>
struct numeric_array_traits {
    static constexpr bool supported = false;
};

template <typename T, typename Allocator>
struct numeric_array_traits<std::vector<T, Allocator>> {
    static constexpr bool supported = is_numeric_array_element_v<T>;
    static constexpr auto extent    = std::dynamic_extent;
    using element_type              = T;
};

template <typename T, std::size_t Size>
struct numeric_array_traits<std::array<T, Size>> {
    static constexpr bool supported = is_numeric_array_element_v<T>;
    static constexpr auto extent    = Size;
    using element_type              = T;
};

template <typename T, std::size_t Extent>
struct numeric_array_traits<std::span<T, Extent>> {
    static constexpr bool supported = is_numeric_array_element_v<T>;
    static constexpr auto extent    = Extent;
    using element_type              = T;
};

template <typename T>
inline constexpr bool is_numeric_array_v = numeric_array_traits<std::remove_cvref_t<T>>::supported;

template <typename T>
using numeric_array_element_t = typename numeric_array_traits<std::remove_cvref_t<T>>::element_type;

template <typename T>
struct is_vector : std::false_type { };

template <typename T, typename Allocator>
struct is_vector<std::vector<T, Allocator>> : std::true_type { };

template <typename T>
inline constexpr bool is_vector_v = is_vector<std::remove_cvref_t<T>>::value;

template <typename T>
struct is_std_array : std::false_type { };

template <typename T, std::size_t Size>
struct is_std_array<std::array<T, Size>> : std::true_type { };

template <typename T>
inline constexpr bool is_std_array_v = is_std_array<std::remove_cvref_t<T>>::value;

template <typename T>
inline constexpr bool is_string_like_v = std::is_same_v<std::remove_cvref_t<T>, std::string> || std::is_same_v<std::remove_cvref_t<T>, std::string_view>;

/// std::stack, std::queue and std::priority_queue: they hold a container and give no iteration.
template <typename T>
concept container_adaptor = requires {
    typename T::container_type;
    typename T::value_type;
} && !std::ranges::range<T>;

template <typename T>
concept priority_adaptor = container_adaptor<T> && requires { typename T::value_compare; };

/// Reads the protected container and comparison of an adaptor, which the standard gives to derived classes.
template <typename Adaptor>
struct adaptor_access : Adaptor {
    [[nodiscard]] static const typename Adaptor::container_type& container(const Adaptor& adaptor) {
        return adaptor.*(&adaptor_access::c);
    }
    [[nodiscard]] static const auto& compare(const Adaptor& adaptor) {
        return adaptor.*(&adaptor_access::comp);
    }
};

/// A std::mdspan, recognized by its interface so that <mdspan> is not required of every standard library.
template <typename T>
concept mdspan_like = requires(const T& view) {
    typename T::element_type;
    typename T::extents_type;
    { T::rank() } -> std::convertible_to<std::size_t>;
    view.data_handle();
    view.extent(std::size_t{});
    view.stride(std::size_t{});
    { view.is_exhaustive() } -> std::convertible_to<bool>;
} && !std::ranges::range<T>;

/// A range of the standard library that the bridge carries as a typed array (numbers) or as a list (anything else):
/// sequence, associative and unordered containers, their flat forms, spans and views. Strings and bitsets have their own encoding.
template <typename T>
concept bridge_range = std::ranges::forward_range<const std::remove_cvref_t<T>&> && !is_string_like_v<T> && !is_bitset_v<T>
                       && !(std::is_array_v<std::remove_cvref_t<T>> && is_character_v<std::remove_all_extents_t<std::remove_cvref_t<T>>>);

template <typename T>
using bridge_range_element_t = std::remove_cv_t<std::ranges::range_value_t<const std::remove_cvref_t<T>&>>;

/// What an element of a container decodes into: its value type, the key of a map entry made assignable.
template <typename V>
struct decoded_element {
    using type = V;
};
template <typename A, typename B>
struct decoded_element<std::pair<const A, B>> {
    using type = std::pair<A, B>;
};
template <typename T>
using container_element_t = typename decoded_element<typename std::remove_cvref_t<T>::value_type>::type;

/// A container the bridge can fill: a std::array, or a range with push_back, insert_after (std::forward_list) or insert.
template <typename T>
concept decodable_container = bridge_range<T> && std::default_initializable<T> && requires { typename T::value_type; }
                              && (is_std_array_v<T> || requires(T& container, container_element_t<T> element) { container.push_back(std::move(element)); }
                                  || requires(T& container, container_element_t<T> element) { container.insert_after(container.before_begin(), std::move(element)); }
                                  || requires(T& container, container_element_t<T> element) { container.insert(std::move(element)); });

/// Whether the reference type of a range designates objects that outlive the iteration: a reference, or a pair or tuple
/// of references.
template <typename Reference>
struct lends_elements : std::is_lvalue_reference<Reference> { };
template <typename... T>
struct lends_elements<std::tuple<T...>> : std::bool_constant<(std::is_lvalue_reference_v<T> && ...)> { };
template <typename A, typename B>
struct lends_elements<std::pair<A, B>> : std::bool_constant<std::is_lvalue_reference_v<A> && std::is_lvalue_reference_v<B>> { };
template <typename Reference>
inline constexpr bool lends_elements_v = lends_elements<Reference>::value;

/// A list is a range whose elements are not numbers (a range of numbers is a typed array): strings, booleans, tuples, typed
/// arrays, bitsets, optionals, variants and other lists.
template <typename T>
struct is_list : std::false_type { };
template <bridge_range T>
struct is_list<T> : std::bool_constant<!is_numeric_array_element_v<bridge_range_element_t<T>>> { };
template <typename T>
inline constexpr bool is_list_v = is_list<std::remove_cvref_t<T>>::value;

/// Tuples and lists nest at most this deep inside a list element, in both codecs (ADR-003): the decoders walk an element
/// recursively, and a browser must not exhaust the stack with a few hundred KiB of headers.
inline constexpr std::size_t maxListTupleDepth = 32;

/// How deep the tuples and lists of a type nest on the wire: 0 for a scalar, a string or a typed array.
template <typename T>
struct wire_depth : std::integral_constant<std::size_t, 0> { };
template <typename T>
inline constexpr std::size_t wire_depth_v = wire_depth<std::remove_cvref_t<T>>::value;
template <typename... T>
struct wire_depth<std::tuple<T...>> : std::integral_constant<std::size_t, 1 + std::max({std::size_t{0}, wire_depth_v<T>...})> { };
template <typename A, typename B>
struct wire_depth<std::pair<A, B>> : std::integral_constant<std::size_t, 1 + std::max(wire_depth_v<A>, wire_depth_v<B>)> { };
template <typename T>
struct wire_depth<std::optional<T>> : std::integral_constant<std::size_t, wire_depth_v<T>> { };
template <typename... T>
struct wire_depth<std::variant<T...>> : std::integral_constant<std::size_t, 1 + std::max({std::size_t{0}, wire_depth_v<T>...})> { };
template <typename T, typename E>
struct wire_depth<std::expected<T, E>> : std::integral_constant<std::size_t, 1 + std::max(wire_depth_v<T>, wire_depth_v<E>)> { };
template <bridge_range T>
struct wire_depth<T>
    : std::integral_constant<std::size_t, is_numeric_array_element_v<bridge_range_element_t<T>> ? 0 : 1 + wire_depth_v<bridge_range_element_t<T>>> { };
template <container_adaptor T>
struct wire_depth<T> : std::integral_constant<std::size_t, wire_depth_v<typename T::container_type>> { };

namespace detail {
/// The deepest nesting among the members of a described structure.
template <typename T>
consteval std::size_t structMemberDepth() {
    std::size_t deepest = 0;
    if constexpr (bridge::listed<T>)
        std::apply(
            [&](const auto&... member) {
                ((deepest = std::max(deepest, wire_depth_v<decltype(std::declval<T&>().*(member.pointer))>)), ...);
            },
            bridge::Struct<T>::fields);
#if defined(__cpp_impl_reflection) && defined(__cpp_expansion_statements)
    else {
        template for (constexpr auto member : std::define_static_array(
                          std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()))) if constexpr (std::meta::is_public(member))
            deepest = std::max(deepest, wire_depth_v<decltype(std::declval<T&>().[:member:])>);
    }
#endif
    return deepest;
}
}  // namespace detail
/// A described structure is the tuple of its fields.
template <typename T>
    requires bridge::described<T> && (!bridge_range<T>) && (!container_adaptor<T>)
struct wire_depth<T> : std::integral_constant<std::size_t, 1 + detail::structMemberDepth<T>()> { };

/// The former name of wire_depth for tuples.
template <typename T>
inline constexpr std::size_t tuple_depth_v = wire_depth_v<T>;

/// The numeric array opcodes form one contiguous run, so membership is a range test rather than a
/// case per element type. The asserts below pin the two ends against an accidental reordering.
static_assert(static_cast<uint8_t>(CodedType::arrayU8) == static_cast<uint8_t>(CodedType::smallArrayU8) + 1);
static_assert(static_cast<uint8_t>(CodedType::arrayDouble) + 1 == static_cast<uint8_t>(CodedType::tuple));
static_assert(static_cast<uint8_t>(CodedType::tuple) + 1 == static_cast<uint8_t>(CodedType::longString));
static_assert(static_cast<uint8_t>(CodedType::longString) + 1 == static_cast<uint8_t>(CodedType::list));

constexpr bool isNumericArrayCode(CodedType type) {
    return type >= CodedType::smallArrayU8 && type <= CodedType::arrayDouble;
}

template <typename T>
consteval CodedType numericArrayCode() {
    using Element = std::remove_cv_t<T>;
    static_assert(is_numeric_array_element_v<Element>, "Unsupported WebFront numeric array element type");
    if (std::is_same_v<Element, float>)
        return CodedType::arrayFloat;
    if (std::is_same_v<Element, double>)
        return CodedType::arrayDouble;
    const bool isSigned = std::is_signed_v<Element>;
    switch (sizeof(Element)) {
        case 1:
            return isSigned ? CodedType::array8 : CodedType::arrayU8;
        case 2:
            return isSigned ? CodedType::array16 : CodedType::arrayU16;
        case 4:
            return isSigned ? CodedType::array32 : CodedType::arrayU32;
        default:
            return isSigned ? CodedType::array64 : CodedType::arrayU64;
    }
}

template <typename T>
class MessageBase {
public:
    [[nodiscard]] std::span<const std::byte> header() const {
        return {reinterpret_cast<const std::byte*>(this), sizeof(typename T::Header)};
    }
    [[nodiscard]] std::span<const std::byte> payload() const {
        return {header().data() + sizeof(typename T::Header), static_cast<const T*>(this)->getPayloadSize()};
    }
    [[nodiscard]] size_t getPayloadSize() const {
        return 0;
    };

    static const T* castFromRawData(std::span<const std::byte> data) {
        if (data.size() < sizeof(typename T::Header))
            throw std::runtime_error("Not enough data to form a message Header");
        auto message = reinterpret_cast<const T*>(data.data());
        if (message->getPayloadSize() > data.size() - sizeof(typename T::Header))
            throw std::runtime_error("Not enough data to form a complete message");
        return message;
    }
};

// First message sent by JS client to WebFront
class Handshake : public MessageBase<Handshake> {
    struct Header {
        Command  command = Command::handshake;
        JSEndian endian  = {};
    } head;
    static_assert(sizeof(Header) == 2, "Handshake header has to be 2 bytes long");
    friend class MessageBase<Handshake>;

public:
    [[nodiscard]] JSEndian getEndian() const {
        return head.endian;
    }
};

// Message sent by WebFront to acknoledge a Handshake message
class Ack : public MessageBase<Ack> {
    struct Header {
        Command  command = Command::ack;
        JSEndian endian  = std::endian::native == std::endian::little ? JSEndian::little : JSEndian::big;
    } head;
    static_assert(sizeof(Header) == 2, "Ack header has to be 2 bytes long");
    friend class MessageBase<Ack>;
};

/// Commands with a text payload
class TextCommand : public MessageBase<TextCommand> {
    struct Header {
        Command   command = Command::textCommand;
        TxtOpcode opcode;
        uint8_t   lengthHi, lengthLo;  // Payload length = (256 * lengthHi) + lengthLo
    } head;
    static_assert(sizeof(Header) == 4, "TextCommand header has to be 4 bytes long");

    std::span<const std::byte> payloadSpan;
    friend class MessageBase<TextCommand>;

public:
    TextCommand(TxtOpcode opcode, std::string_view text)
        : head{.opcode = opcode, .lengthHi = static_cast<uint8_t>(text.size() >> 8), .lengthLo = static_cast<uint8_t>(text.size())},
          payloadSpan{reinterpret_cast<const std::byte*>(text.data()), text.size()} { }

    [[nodiscard]] std::span<const std::byte> payload() const {
        return payloadSpan;
    }
    [[nodiscard]] size_t getPayloadSize() const {
        return static_cast<uint16_t>(256 * head.lengthHi + head.lengthLo);
    }
};

/// Shared header layout for function call/return messages
template <Command Cmd>
struct FunctionCallHeader {
    Command       command         = Cmd;
    uint8_t       parametersCount = 0;  // parameter 0 is the function name so parametersCount is always at least 1
    std::uint16_t reserved        = 0;  // zero: keeps the identifier and the size aligned
    CallId        callId{};
    uint32_t      parametersDataSize = 0;
};
static_assert(sizeof(FunctionCallHeader<Command::callFunction>) == 12, "FunctionCall header has to be 12 bytes long");

/// Shared encode/decode logic for FunctionCall and FunctionReturn
template <typename Derived, Command Cmd, http::BuffersPolicyType Policy>
class FunctionCallBase : public MessageBase<Derived> {
public:
    using Header = FunctionCallHeader<Cmd>;

protected:
    Header                                                head{};
    std::array<std::byte, Policy::functionCallBufferSize> buffer{};
    size_t                                                encodeBufferIndex = 0;
    // Packed bytes must outlive encodeParameter and remain stable as later parameters are added.
    std::vector<std::vector<std::uint8_t>> packedBitsets;
    // The numbers of a range that is not contiguous, and the extents of an mdspan, copied so that the frame can borrow them.
    std::vector<std::vector<std::byte>> copiedArrays;
    friend class MessageBase<Derived>;

    template <std::size_t N, typename WebSocketFrame>
    void encodeBitset(const std::bitset<N>& value, WebSocketFrame& frame) {
        constexpr auto byteCount = N / 8 + (N % 8 != 0);
        static_assert(byteCount <= std::numeric_limits<std::uint32_t>::max());
        auto& bytes = packedBitsets.emplace_back(byteCount, std::uint8_t{});
        if constexpr (N != 0)
            for (std::size_t i = 0; i < N; ++i)
                if (value[i])
                    bytes[i / 8] |= static_cast<std::uint8_t>(1u << (i % 8));
        encodeNumericArray(bytes, frame);
    }

    template <typename SizeType, typename WebSocketFrame>
    void encodeTypeHeader(msg::CodedType type, SizeType size, WebSocketFrame& frame) {
        if (encodeBufferIndex + 1 + sizeof(size) > buffer.size())
            throw http::BufferOverflowException("FunctionCall encode buffer overflow");
        frame.addBuffer(std::span(&buffer[encodeBufferIndex], 1 + sizeof(size)));
        buffer[encodeBufferIndex++] = static_cast<std::byte>(type);
        std::copy_n(reinterpret_cast<const std::byte*>(&size), sizeof(size), &buffer[encodeBufferIndex]);
        encodeBufferIndex += sizeof(size);
        incrementPayloadSize(1 + sizeof(size));
    }

    /// A string of up to this many bytes has a 16-bit length; a longer one is a longString with a 32-bit length.
    static constexpr size_t maxShortStringBytes = std::numeric_limits<std::uint16_t>::max();

    /// The largest payload this policy lets a message carry: its maxMessageSize less the 8-byte header, and at most
    /// what the 32-bit payload size of the header can express. The receiving side enforces the same limit on the socket.
    static constexpr size_t maxPayloadBytes() {
        constexpr size_t limit = http::maxMessageSize<Policy>();
        constexpr size_t head  = sizeof(Header);
        return std::min<size_t>(limit > head ? limit - head : 0, std::numeric_limits<std::uint32_t>::max());
    }

    /// Refuses, before anything is queued, an encoding that would take the message past maxPayloadBytes().
    void reservePayload(size_t bytes) const {
        if (bytes > maxPayloadBytes() || getPayloadSize() > maxPayloadBytes() - bytes)
            throw std::length_error("WebFront message exceeds the maximum message size of the buffers policy");
    }

    /// Encodes a string with the smallest header its byte length allows (smallString, string or longString).
    template <typename WebSocketFrame>
    void encodeString(const char* str, size_t size, WebSocketFrame& frame) {
        using namespace std;
        const auto headerSize = size < 256 ? 2u : size <= maxShortStringBytes ? 3u : 5u;
        if (size > numeric_limits<uint32_t>::max())
            throw std::length_error("WebFront strings cannot exceed 4294967295 bytes");
        reservePayload(headerSize + size);
        if (size < 256)
            encodeTypeHeader(msg::CodedType::smallString, static_cast<uint8_t>(size), frame);
        else if (size <= maxShortStringBytes)
            encodeTypeHeader(msg::CodedType::string, static_cast<uint16_t>(size), frame);
        else
            encodeTypeHeader(msg::CodedType::longString, static_cast<uint32_t>(size), frame);
        frame.addBuffer(span(reinterpret_cast<const std::byte*>(str), size));
        incrementPayloadSize(size);
    }

    template <typename WebSocketFrame>
    void encodeBool(bool value, WebSocketFrame& frame) {
        using namespace std;
        if (encodeBufferIndex + 1 > buffer.size())
            throw http::BufferOverflowException("FunctionCall encode buffer overflow");
        frame.addBuffer(span(&buffer[encodeBufferIndex], 1));
        buffer[encodeBufferIndex++] = static_cast<std::byte>(value ? msg::CodedType::booleanTrue : msg::CodedType::booleanFalse);
        incrementPayloadSize(1);
    }

    /// The absence of a value: an empty std::optional, std::monostate, the value of a std::expected<void, E>.
    template <typename WebSocketFrame>
    void encodeUndefined(WebSocketFrame& frame) {
        if (encodeBufferIndex + 1 > buffer.size())
            throw http::BufferOverflowException("FunctionCall encode buffer overflow");
        frame.addBuffer(std::span(&buffer[encodeBufferIndex], 1));
        buffer[encodeBufferIndex++] = static_cast<std::byte>(msg::CodedType::undefined);
        incrementPayloadSize(1);
    }

    template <typename WebSocketFrame>
    void encodeNumber(double number, WebSocketFrame& frame) {
        using namespace std;
        if (encodeBufferIndex + 1 + sizeof(number) > buffer.size())
            throw http::BufferOverflowException("FunctionCall encode buffer overflow");
        frame.addBuffer(span(&buffer[encodeBufferIndex], 1 + sizeof(number)));
        buffer[encodeBufferIndex++] = static_cast<std::byte>(msg::CodedType::number);
        copy_n(reinterpret_cast<const std::byte*>(&number), sizeof(number), &buffer[encodeBufferIndex]);
        encodeBufferIndex += sizeof(number);
        incrementPayloadSize(1 + sizeof(number));
    }

    /// The code of an exception: the one a BridgeError carries, the generic one for any other.
    static std::string_view exceptionCode(const std::exception& e) {
        if (const auto* typed = dynamic_cast<const BridgeError*>(&e))
            return typed->code();
        return bridge_code::generic;
    }

    template <typename WebSocketFrame>
    void encodeException(const std::exception& e, WebSocketFrame& frame) {
        using namespace std;
        const auto code = exceptionCode(e);
        if (encodeBufferIndex + 1 + 1 + sizeof(uint16_t) > buffer.size())
            throw http::BufferOverflowException("FunctionCall encode buffer overflow");
        // The message is cut to what the policy's message size leaves after the code, so that the rejection always reaches the
        // other side; only a policy too small for the code itself cannot carry one.
        const size_t overhead = 2 + code.size() + 2;
        reservePayload(overhead);
        const auto text = fitStringLength(e.what(), maxPayloadBytes() - getPayloadSize() - overhead);
        reservePayload(overhead + text.size());
        encodeTypeHeader(msg::CodedType::exception, static_cast<uint8_t>(code.size()), frame);
        frame.addBuffer(span(reinterpret_cast<const std::byte*>(code.data()), code.size()));
        incrementPayloadSize(code.size());
        const auto size = static_cast<uint16_t>(text.size());
        frame.addBuffer(span(&buffer[encodeBufferIndex], sizeof(size)));
        copy_n(reinterpret_cast<const std::byte*>(&size), sizeof(size), &buffer[encodeBufferIndex]);
        encodeBufferIndex += sizeof(size);
        incrementPayloadSize(sizeof(size));
        frame.addBuffer(span(reinterpret_cast<const std::byte*>(text.data()), text.size()));
        incrementPayloadSize(text.size());
    }

    /// An error message must still reach the other side, so an overlong one is cut to `limit` bytes (at most the 16-bit
    /// length of an exception) before the first UTF-8 character that would not fit whole.
    static std::string_view fitStringLength(std::string_view text, size_t limit = maxShortStringBytes) {
        limit = std::min(limit, maxShortStringBytes);
        if (text.size() <= limit)
            return text;
        size_t cut = limit;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
            --cut;
        return text.substr(0, cut);
    }

    /// Encodes a typed array: its header, then its elements copied by reference into the frame.
    template <typename Array, typename WebSocketFrame>
    void encodeNumericArray(const Array& value, WebSocketFrame& frame) {
        using Element = std::remove_cv_t<numeric_array_element_t<Array>>;
        encodeNumericElements<Element>(reinterpret_cast<const std::byte*>(value.data()), value.size(), frame);
    }

    /// The header of a typed array of `elementCount` elements of type Element, then the bytes at `bytes`, which the frame borrows.
    template <typename Element, typename WebSocketFrame>
    void encodeNumericElements(const std::byte* bytes, std::size_t elementCount, WebSocketFrame& frame) {
        if (elementCount > std::numeric_limits<std::uint32_t>::max())
            throw std::length_error("WebFront arrays cannot exceed 4294967295 elements");
        if (elementCount > std::numeric_limits<std::size_t>::max() / sizeof(Element))
            throw std::length_error("WebFront array byte size overflow");

        if (numericArrayCode<Element>() == CodedType::arrayU8 && elementCount < 256)
            encodeTypeHeader(CodedType::smallArrayU8, static_cast<std::uint8_t>(elementCount), frame);
        else
            encodeTypeHeader(numericArrayCode<Element>(), static_cast<std::uint32_t>(elementCount), frame);

        const auto byteCount = elementCount * sizeof(Element);
        reservePayload(byteCount);  // its header was counted by encodeTypeHeader
        frame.addBuffer(std::span(bytes, byteCount));
        incrementPayloadSize(byteCount);
    }

    /// Encodes the numbers of a range that is not contiguous (a std::deque, a std::set, a view): copied, then sent as a typed array.
    template <typename Range, typename WebSocketFrame>
    void encodeCopiedNumbers(const Range& range, WebSocketFrame& frame) {
        using Element = bridge_range_element_t<Range>;
        auto& bytes   = copiedArrays.emplace_back();
        if constexpr (std::ranges::sized_range<const Range&>)
            bytes.reserve(static_cast<std::size_t>(std::ranges::size(range)) * sizeof(Element));
        std::size_t count = 0;
        for (const Element element : range) {
            const auto* raw = reinterpret_cast<const std::byte*>(&element);
            bytes.insert(bytes.end(), raw, raw + sizeof(Element));
            ++count;
        }
        encodeNumericElements<Element>(bytes.data(), count, frame);
    }

    /// Encodes a range of the standard library: a typed array when its elements are numbers, a list otherwise.
    template <typename Range, typename WebSocketFrame>
    void encodeRange(const Range& range, WebSocketFrame& frame) {
        using Element = bridge_range_element_t<Range>;
        static_assert(!std::is_same_v<Element, std::remove_cv_t<Range>>, "WebFront cannot encode a range whose elements are of its own type");
        static_assert(!is_character_v<Element>, "WebFront does not encode a range of characters: use std::string, or std::uint8_t for bytes");
        if constexpr (is_numeric_array_element_v<Element>) {
            if constexpr (std::ranges::contiguous_range<const Range&> && std::ranges::sized_range<const Range&>)
                encodeNumericElements<Element>(reinterpret_cast<const std::byte*>(std::ranges::data(range)),
                                               static_cast<std::size_t>(std::ranges::size(range)),
                                               frame);
            else
                encodeCopiedNumbers(range, frame);
        } else {
            static_assert(wire_depth_v<Element> <= maxListTupleDepth, "WebFront list elements nest tuples and lists at most 32 deep");
            const auto count = static_cast<std::size_t>(std::ranges::distance(range));
            if (count > std::numeric_limits<std::uint32_t>::max())
                throw std::length_error("WebFront lists cannot exceed 4294967295 elements");
            encodeTypeHeader(msg::CodedType::list, static_cast<std::uint32_t>(count), frame);
            // The frame borrows what it encodes: an element must be an object of the range, or a pair or tuple of references
            // to such objects (a std::flat_map). Only a boolean, which is copied, may be computed (a std::vector<bool>).
            using Reference = std::ranges::range_reference_t<const Range&>;
            static_assert(lends_elements_v<Reference> || std::is_same_v<Element, bool>,
                          "WebFront cannot encode a range that computes its elements: the frame borrows them; store them in a container first");
            for (auto&& item : range) {
                if constexpr (lends_elements_v<Reference>)
                    encodeParameter(item, frame);
                else
                    encodeBool(static_cast<bool>(item), frame);
            }
        }
    }

    /// Encodes a std::stack or a std::queue as its container, and a std::priority_queue in the order it would be popped.
    template <typename Adaptor, typename WebSocketFrame>
    void encodeAdaptor(const Adaptor& adaptor, WebSocketFrame& frame) {
        const auto& container = adaptor_access<Adaptor>::container(adaptor);
        if constexpr (priority_adaptor<Adaptor>) {
            using Element = typename Adaptor::value_type;
            std::vector<const Element*> order;
            order.reserve(container.size());
            for (const auto& element : container)
                order.push_back(&element);
            const auto& compare = adaptor_access<Adaptor>::compare(adaptor);
            std::ranges::stable_sort(order, [&](const Element* left, const Element* right) {
                return compare(*right, *left);
            });
            encodeRange(order | std::views::transform([](const Element* element) -> const Element& {
                            return *element;
                        }),
                        frame);
        } else
            encodeParameter(container, frame);
    }

    /// Encodes a std::mdspan as the tuple of its elements (a typed array, in row-major order) and of its extents (a Uint32Array).
    template <typename View, typename WebSocketFrame>
    void encodeMdspan(const View& view, WebSocketFrame& frame) {
        using Element = std::remove_cv_t<typename View::element_type>;
        static_assert(is_numeric_array_element_v<Element>, "WebFront encodes a std::mdspan of numbers only");
        const std::size_t rank = View::rank();
        auto&             raw  = copiedArrays.emplace_back(rank * sizeof(std::uint32_t));
        std::size_t       size = 1;
        for (std::size_t dimension = rank; dimension-- > 0;) {
            const auto extent = static_cast<std::size_t>(view.extent(dimension));
            if (!view.is_exhaustive() || static_cast<std::size_t>(view.stride(dimension)) != size)
                throw std::invalid_argument("WebFront encodes a std::mdspan whose elements are contiguous in row-major order only");
            if (extent > std::numeric_limits<std::uint32_t>::max())
                throw std::length_error("WebFront arrays cannot exceed 4294967295 elements");
            const auto narrow = static_cast<std::uint32_t>(extent);
            std::memcpy(raw.data() + dimension * sizeof(narrow), &narrow, sizeof(narrow));
            size *= extent;
        }
        encodeTypeHeader(msg::CodedType::tuple, std::uint8_t{2}, frame);
        encodeNumericElements<Element>(reinterpret_cast<const std::byte*>(std::to_address(view.data_handle())), size, frame);
        encodeNumericElements<std::uint32_t>(raw.data(), rank, frame);
    }

public:
    void reset() {
        head.parametersCount    = 0;
        head.callId             = 0;
        head.parametersDataSize = 0;
        encodeBufferIndex       = 0;
        packedBitsets.clear();
        copiedArrays.clear();
    }
    void setParametersCount(uint8_t parametersCount) {
        head.parametersCount = parametersCount;
    }
    void setCallId(CallId callId) {
        head.callId = callId;
    }
    void setPayloadSize(uint32_t size) {
        head.parametersDataSize = size;
    }
    [[nodiscard]] uint8_t getParametersCount() const {
        return head.parametersCount;
    }
    [[nodiscard]] CallId getCallId() const {
        return head.callId;
    }
    [[nodiscard]] size_t getPayloadSize() const {
        return head.parametersDataSize;
    }
    /// Adds encoded bytes to the payload size, refusing a message past the policy's maximum.
    void incrementPayloadSize(auto value) {
        reservePayload(static_cast<size_t>(value));
        setPayloadSize(static_cast<uint32_t>(getPayloadSize()) + static_cast<uint32_t>(value));
    }
    [[nodiscard]] std::tuple<std::string, std::span<const std::byte>> getFunctionName() const {
        if (getParametersCount() == 0)
            throw std::runtime_error("Function call has no function name");
        std::string functionName;
        auto        data = this->payload();
        decodeParameter(functionName, data);
        return {functionName, data};
    }

    /// Encodes one parameter of any supported type; a tuple or a list counts as a single parameter.
    template <typename T, typename WebSocketFrame>
    void encodeParameter(T&& t, WebSocketFrame& frame) {
        using namespace std;
        using ParamType = remove_cvref_t<T>;
        // Counted once encoded, so a parameter that fails to encode is not counted. A tuple is one
        // parameter: its elements, encoded recursively, must not inflate the top-level count.
        const auto parametersCountBefore = getParametersCount();

        if constexpr (is_tuple_v<ParamType> || is_pair_v<ParamType>) {
            static_assert(tuple_size_v<ParamType> <= 255, "WebFront tuples cannot exceed 255 elements");
            uint8_t nbParams = static_cast<uint8_t>(tuple_size<ParamType>::value);
            encodeTypeHeader(msg::CodedType::tuple, nbParams, frame);
            std::apply(
                [&](auto&... tupleArgs) {
                    ((encodeParameter(tupleArgs, frame)), ...);
                },
                t);
        } else if constexpr (bridge::described<ParamType>) {
            // A named structure is the tuple of its fields, in the order of its description.
            static_assert(bridge::fieldCount<ParamType>() <= 255, "A WebFront structure cannot exceed 255 fields");
            encodeTypeHeader(msg::CodedType::tuple, static_cast<uint8_t>(bridge::fieldCount<ParamType>()), frame);
            bridge::forEachField(t, [&](const auto&, const auto& member) {
                encodeParameter(member, frame);
            });
        } else if constexpr (is_optional_v<ParamType>) {
            if (t.has_value())
                encodeParameter(*t, frame);
            else
                encodeUndefined(frame);
        } else if constexpr (is_same_v<ParamType, monostate>)
            encodeUndefined(frame);
        else if constexpr (is_variant_v<ParamType>) {
            // The index of the alternative, then its value: a discriminated union for the page.
            encodeTypeHeader(msg::CodedType::tuple, uint8_t{2}, frame);
            encodeNumber(static_cast<double>(t.index()), frame);
            std::visit(
                [&](const auto& alternative) {
                    encodeParameter(alternative, frame);
                },
                t);
        } else if constexpr (is_expected_v<ParamType>) {
            // Whether it holds a value, then the value or the error.
            encodeTypeHeader(msg::CodedType::tuple, uint8_t{2}, frame);
            encodeBool(t.has_value(), frame);
            if (!t.has_value())
                encodeParameter(t.error(), frame);
            else if constexpr (is_void_v<typename ParamType::value_type>)
                encodeUndefined(frame);
            else
                encodeParameter(*t, frame);
        } else if constexpr (is_same_v<ParamType, bool>)
            encodeBool(t, frame);
        else if constexpr (is_arithmetic_v<ParamType>)
            encodeNumber(static_cast<double>(t), frame);
        else if constexpr (is_bitset_v<ParamType>)
            encodeBitset(t, frame);
        else if constexpr (is_numeric_array_v<ParamType>)
            encodeNumericArray(t, frame);
        else if constexpr (is_array_v<ParamType> && is_same_v<remove_all_extents_t<ParamType>, char>) {
            if constexpr (is_bounded_array_v<ParamType>)
                encodeString(t, extent_v<ParamType> - 1, frame);
            else
                encodeString(t, char_traits<char>::length(t), frame);
        } else if constexpr (is_same_v<ParamType, const char*> || is_same_v<ParamType, char*>)
            encodeString(t, char_traits<char>::length(t), frame);
        else if constexpr (is_same_v<ParamType, string> or is_same_v<ParamType, string_view>)
            encodeString(t.data(), t.size(), frame);
        else if constexpr (is_pointer_v<ParamType>)
            static_assert(!is_pointer_v<ParamType>, "Pointers cannot be used by JSFunction");
        else if constexpr (is_base_of_v<std::exception, ParamType>)
            encodeException(t, frame);
        else if constexpr (container_adaptor<ParamType>)
            encodeAdaptor(t, frame);
        else if constexpr (mdspan_like<ParamType>)
            encodeMdspan(t, frame);
        else if constexpr (bridge_range<ParamType>)
            encodeRange(t, frame);
        else
            static_assert(!sizeof(ParamType), "This type does not cross the WebFront bridge: see the supported types in docs/BRIDGE_TYPES.md");
        setParametersCount(static_cast<uint8_t>(parametersCountBefore + 1));
    }

    /// Decodes the next parameter of the payload into `param` and advances `data` past it; throws if the type does not match.
    template <typename T>
    static void decodeParameter(T& param, std::span<const std::byte>& data) {
        if (data.empty())
            throw std::runtime_error("Not enough data for msg::FunctionCall::decodeParameter");
        const auto type = static_cast<CodedType>(data[0]);
        if constexpr (is_optional_v<T>) {
            if (type == CodedType::undefined) {
                param.reset();
                data = data.subspan(1);
                return;
            }
            typename T::value_type value{};
            decodeParameter(value, data);
            param = std::move(value);
            return;
        } else if constexpr (std::is_same_v<T, std::monostate>) {
            if (type != CodedType::undefined)
                throw std::runtime_error("Wrong parameter type: no value expected");
            data = data.subspan(1);
            return;
        } else if constexpr (bridge::described<T>)
            return decodeStruct(param, data);
        else if constexpr (is_variant_v<T>)
            return decodeVariant(param, data);
        else if constexpr (is_expected_v<T>)
            return decodeExpected(param, data);
        else if constexpr (container_adaptor<T>)
            return decodeAdaptor(param, data);
        if (type == CodedType::undefined)
            throw std::runtime_error("Wrong parameter type: a value is expected and none was given");
        if (type == CodedType::booleanTrue || type == CodedType::booleanFalse)
            return decodeBoolean(param, data);
        if (type == CodedType::smallString)
            return decodeSmallString(param, data);
        if (type == CodedType::string)
            return decodeLongString(param, data);
        if (type == CodedType::exception)
            return decodeExceptionMessage(param, data);
        if (type == CodedType::longString)
            return decodeHugeString(param, data);
        if (type == CodedType::number)
            return decodeNumber(param, data);
        if (isNumericArrayCode(type))
            return decodeArray(param, data);
        if (type == CodedType::tuple)
            return decodeTuple(param, data);
        if (type == CodedType::list)
            return decodeList(param, data);
        throw std::runtime_error("Unsupported coded parameter type");
    }

private:
    /// Each decodeXxx helper consumes the bytes it decoded from 'data', so a type mismatch has to throw
    /// rather than return: leaving 'data' unconsumed would silently desynchronise every later parameter.
    template <typename T>
    static void decodeBoolean(T& param, std::span<const std::byte>& data) {
        if constexpr (std::is_same_v<T, bool>) {
            param = static_cast<CodedType>(data[0]) == CodedType::booleanTrue;
            data  = data.subspan(1);
        } else
            throw std::runtime_error("Wrong parameter type: bool expected");
    }

    template <typename T>
    static void decodeSmallString(T& param, std::span<const std::byte>& data) {
        if constexpr (std::is_same_v<T, std::string>) {
            if (data.size() < 2u)
                throw std::runtime_error("Truncated smallString header");
            const auto size = static_cast<size_t>(data[1]);
            if (data.size() < 2u + size)
                throw std::runtime_error("Truncated smallString payload");
            param = std::string(reinterpret_cast<const char*>(data.data() + 2), size);
            data  = data.subspan(2 + size);
        } else
            throw std::runtime_error("Wrong parameter type: std::string expected");
    }

    /// Decodes a string with a 16-bit length.
    template <typename T>
    static void decodeLongString(T& param, std::span<const std::byte>& data) {
        if constexpr (std::is_same_v<T, std::string>) {
            if (data.size() < 3u)
                throw std::runtime_error("Truncated string header");
            uint16_t size;
            std::copy_n(&data[1], sizeof(size), reinterpret_cast<std::byte*>(&size));
            if (data.size() < 3u + size)
                throw std::runtime_error("Truncated string payload");
            param = std::string(reinterpret_cast<const char*>(data.data() + 3), size);
            data  = data.subspan(3 + size);
        } else
            throw std::runtime_error("Wrong parameter type: std::string expected");
    }

public:
    /// An exception: its code and its message. Throws when it is truncated.
    static void decodeException(std::string& code, std::string& message, std::span<const std::byte>& data) {
        if (data.size() < 2u || static_cast<CodedType>(data[0]) != CodedType::exception)
            throw std::runtime_error("Truncated exception header");
        const auto codeSize = static_cast<size_t>(data[1]);
        if (data.size() < 2u + codeSize + 2u)
            throw std::runtime_error("Truncated exception code");
        std::uint16_t messageSize;
        std::memcpy(&messageSize, data.data() + 2 + codeSize, sizeof(messageSize));
        if (data.size() - (4u + codeSize) < messageSize)
            throw std::runtime_error("Truncated exception message");
        code    = std::string(reinterpret_cast<const char*>(data.data() + 2), codeSize);
        message = std::string(reinterpret_cast<const char*>(data.data() + 4 + codeSize), messageSize);
        data    = data.subspan(4 + codeSize + messageSize);
    }

private:
    /// Decoded as a string, an exception is its message.
    template <typename T>
    static void decodeExceptionMessage(T& param, std::span<const std::byte>& data) {
        if constexpr (std::is_same_v<T, std::string>) {
            std::string code;
            decodeException(code, param, data);
        } else
            throw std::runtime_error("Wrong parameter type: std::string expected");
    }

    /// Decodes a longString (32-bit length) into a std::string, refusing a header or payload cut short.
    template <typename T>
    static void decodeHugeString(T& param, std::span<const std::byte>& data) {
        if constexpr (std::is_same_v<T, std::string>) {
            if (data.size() < 5u)
                throw std::runtime_error("Truncated longString header");
            std::uint32_t size;
            std::memcpy(&size, data.data() + 1, sizeof(size));
            if (data.size() - 5u < size)
                throw std::runtime_error("Truncated longString payload");
            param = std::string(reinterpret_cast<const char*>(data.data() + 5), size);
            data  = data.subspan(5 + static_cast<size_t>(size));
        } else
            throw std::runtime_error("Wrong parameter type: std::string expected");
    }

    /** @brief Rejects wire numbers that cannot be converted to the requested integer type. */
    template <typename T>
    static void validateIntegerRange(double value) {
        if (!std::isfinite(value))
            throw std::runtime_error("Number is outside the integer result range");
        // The upper power-of-two bound is exclusive: double cannot represent
        // INT64_MAX/UINT64_MAX exactly. Compare after truncation, as the cast does.
        const auto truncated = std::trunc(value);
        const auto upper     = std::ldexp(1.0, std::numeric_limits<T>::digits);
        const auto lower     = std::is_signed_v<T> ? -upper : 0.0;
        if (truncated < lower || truncated >= upper)
            throw std::runtime_error("Number is outside the integer result range");
    }

    template <typename T>
    static void decodeNumber(T& param, std::span<const std::byte>& data) {
        if constexpr (std::is_arithmetic_v<T>) {
            double value;
            if (data.size() < 1u + sizeof(value))
                throw std::runtime_error("Truncated 'number' payload");
            std::copy_n(&data[1], sizeof(value), reinterpret_cast<std::byte*>(&value));
            if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>)
                validateIntegerRange<T>(value);
            param = static_cast<T>(value);
            data  = data.subspan(1 + sizeof(value));
        } else
            throw std::runtime_error("Wrong parameter type: arithmetic type expected");
    }

    template <typename T>
    static void decodeArray(T& param, std::span<const std::byte>& data) {
        if constexpr (is_bitset_v<T>)
            decodeBitset(param, data);
        else if constexpr (is_numeric_array_v<T> && (is_vector_v<T> || is_std_array_v<T>))
            decodeNumericArray(param, data);
        else if constexpr (decodable_container<T>) {
            // The numbers of a std::deque, a std::list, a std::set...: read as a typed array, then given one by one.
            using Element = container_element_t<T>;
            if constexpr (is_numeric_array_element_v<Element>) {
                std::vector<Element> numbers;
                decodeNumericArray(numbers, data);
                ContainerFiller<T> filler{numbers.size()};
                for (auto& number : numbers)
                    filler.add(std::move(number));
                param = std::move(filler).take();
            } else
                throw std::runtime_error("Wrong parameter type: a typed array was given for a container that does not hold numbers");
        } else
            throw std::runtime_error("Wrong parameter type: owning numeric array expected");
    }

    /// The bytes a typed array code gives to each element.
    static constexpr std::size_t numericArrayElementSize(CodedType type) {
        switch (type) {
            case CodedType::smallArrayU8:
            case CodedType::arrayU8:
            case CodedType::array8:
                return 1;
            case CodedType::arrayU16:
            case CodedType::array16:
                return 2;
            case CodedType::arrayU32:
            case CodedType::array32:
            case CodedType::arrayFloat:
                return 4;
            default:
                return 8;
        }
    }

    /// The shape of a wire value: two elements of a list must have shapes that agree. Any string header is a string, the
    /// short and the regular Uint8Array are one array type, a tuple has the shapes of its fields and a list the shape its
    /// elements share. The absence of a value (an empty std::optional) agrees with any shape, as an empty list does with any list.
    struct WireShape {
        char                   kind = 'u';  // u: no value, b, n, s, a: typed array, (: tuple, [: list
        CodedType              array{};
        std::vector<WireShape> fields{};    // of a tuple; of a list, the shape of its elements once one is known
    };

    /// Makes `into` the shape both agree on; false when they do not.
    static bool unifyShapes(WireShape& into, const WireShape& other) {
        if (other.kind == 'u')
            return true;
        if (into.kind == 'u') {
            into = other;
            return true;
        }
        if (into.kind != other.kind)
            return false;
        if (into.kind == 'a')
            return into.array == other.array;
        if (into.kind == '(') {
            if (into.fields.size() != other.fields.size())
                return false;
            for (std::size_t field = 0; field < into.fields.size(); ++field)
                if (!unifyShapes(into.fields[field], other.fields[field]))
                    return false;
            return true;
        }
        if (into.kind == '[') {
            if (other.fields.empty())
                return true;
            if (into.fields.empty()) {
                into.fields = other.fields;
                return true;
            }
            return unifyShapes(into.fields.front(), other.fields.front());
        }
        return true;
    }

    static constexpr std::size_t maxShapeDepth = maxListTupleDepth;

    /// Walks the value at the start of `data` without decoding it: gives its shape and returns the bytes it takes. The
    /// elements of a list met on the way must agree, and tuples and lists nest at most maxShapeDepth deep.
    static std::size_t readWireShape(std::span<const std::byte> data, WireShape& shape, std::size_t depth = 0) {
        if (data.empty())
            throw std::runtime_error("Truncated list element");
        const auto type = static_cast<CodedType>(data[0]);
        const auto need = [&](std::size_t bytes) {
            if (data.size() < bytes)
                throw std::runtime_error("Truncated list element");
        };
        std::uint32_t size{};
        if (type == CodedType::undefined) {
            shape.kind = 'u';
            return 1;
        }
        if (type == CodedType::booleanTrue || type == CodedType::booleanFalse) {
            shape.kind = 'b';
            return 1;
        }
        if (type == CodedType::number) {
            need(9);
            shape.kind = 'n';
            return 9;
        }
        if (type == CodedType::smallString) {
            need(2);
            const auto total = 2 + static_cast<std::size_t>(data[1]);
            need(total);
            shape.kind = 's';
            return total;
        }
        if (type == CodedType::string || type == CodedType::longString) {
            const std::size_t header = type == CodedType::string ? 3 : 5;
            need(header);
            if (type == CodedType::string) {
                std::uint16_t shortSize;
                std::memcpy(&shortSize, data.data() + 1, sizeof(shortSize));
                size = shortSize;
            } else
                std::memcpy(&size, data.data() + 1, sizeof(size));
            if (data.size() - header < size)
                throw std::runtime_error("Truncated list element");
            shape.kind = 's';
            return header + size;
        }
        if (isNumericArrayCode(type)) {
            const bool        compact = type == CodedType::smallArrayU8;
            const std::size_t header  = compact ? 2 : 5;
            need(header);
            if (compact)
                size = static_cast<std::uint8_t>(data[1]);
            else
                std::memcpy(&size, data.data() + 1, sizeof(size));
            const auto bytes = static_cast<std::size_t>(size) * numericArrayElementSize(type);
            if (data.size() - header < bytes)
                throw std::runtime_error("Truncated list element");
            shape.kind  = 'a';
            shape.array = compact ? CodedType::arrayU8 : type;
            return header + bytes;
        }
        if (type == CodedType::tuple) {
            if (depth >= maxShapeDepth)
                throw std::runtime_error("List element tuples and lists are nested too deeply");
            need(2);
            std::size_t used = 2;
            shape.kind       = '(';
            shape.fields.resize(static_cast<std::size_t>(data[1]));
            for (auto& field : shape.fields)
                used += readWireShape(data.subspan(used), field, depth + 1);
            return used;
        }
        if (type == CodedType::list) {
            if (depth >= maxShapeDepth)
                throw std::runtime_error("List element tuples and lists are nested too deeply");
            need(5);
            std::memcpy(&size, data.data() + 1, sizeof(size));
            if (size > data.size() - 5)
                throw std::runtime_error("List length exceeds the message");
            std::size_t used = 5;
            shape.kind       = '[';
            WireShape common;
            for (std::uint32_t index = 0; index < size; ++index) {
                WireShape element;
                used += readWireShape(data.subspan(used), element, depth + 1);
                if (!unifyShapes(common, element))
                    throw std::runtime_error("List elements are not of one type");
            }
            if (size != 0)
                shape.fields.push_back(std::move(common));
            return used;
        }
        throw std::runtime_error("A list element cannot be an exception or of an unknown type");
    }

    /// Fills a container with the elements decoded for it, whatever its way of taking one, and refuses the second
    /// occurrence of a key in a container that holds each key once.
    template <typename T>
    class ContainerFiller {
        using Element                 = container_element_t<T>;
        static constexpr bool appends = requires(T& container, Element element) { container.push_back(std::move(element)); };
        static constexpr bool chains  = !appends
                                        && requires(T& container, Element element) { container.insert_after(container.before_begin(), std::move(element)); };
        T                     result{};
        std::size_t           index = 0;
        // The last element of a std::forward_list, which only inserts after a position.
        std::conditional_t<chains, typename T::iterator, std::monostate> tail{};

    public:
        explicit ContainerFiller(std::size_t count) {
            if constexpr (is_std_array_v<T>) {
                if (count != result.size())
                    throw std::runtime_error("Fixed-size array length does not match the number of elements received");
            } else if constexpr (requires { result.reserve(count); })
                result.reserve(std::min<std::size_t>(count, 1024));
            if constexpr (chains)
                tail = result.before_begin();
        }
        void add(Element&& element) {
            if constexpr (is_std_array_v<T>)
                result[index] = std::move(element);
            else if constexpr (appends)
                result.push_back(std::move(element));
            else if constexpr (chains)
                tail = result.insert_after(tail, std::move(element));
            else {
                auto inserted = result.insert(std::move(element));
                if constexpr (requires { inserted.second; })
                    if (!inserted.second)
                        throw std::runtime_error("A key occurs twice in the elements of a set or a map");
            }
            ++index;
        }
        [[nodiscard]] T take() && {
            return std::move(result);
        }
    };

    /// The elements of a list, decoded into the container T. A list holds at least one byte per element and no
    /// exception: a count the message cannot hold, or such an element, is refused before it is decoded.
    template <typename T>
    static void decodeListElements(T& param, std::size_t count, std::span<const std::byte>& data) {
        using Element = container_element_t<T>;
        ContainerFiller<T> filler{count};
        // Decoding into the destination type is not enough to prove the elements alike (a number decodes as a bool): their
        // shapes on the wire must agree.
        WireShape common;
        for (std::size_t index = 0; index < count; ++index) {
            WireShape shape;
            readWireShape(data, shape);
            if (!unifyShapes(common, shape))
                throw std::runtime_error("List elements are not of one type");
            Element element{};
            decodeParameter(element, data);
            filler.add(std::move(element));
        }
        param = std::move(filler).take();
    }

    /// Decodes a list into a container; a count larger than the bytes that follow is refused before any allocation.
    template <typename T>
    static void decodeList(T& param, std::span<const std::byte>& data) {
        if constexpr (decodable_container<T>) {
            if (data.size() < 5u)
                throw std::runtime_error("Truncated list header");
            std::uint32_t count;
            std::memcpy(&count, data.data() + 1, sizeof(count));
            data = data.subspan(5);
            if (count > data.size())
                throw std::runtime_error("List length exceeds the message");
            decodeListElements(param, count, data);
        } else
            throw std::runtime_error("Wrong parameter type: a list was given for a destination that is not a container");
    }

    /// Decodes a tuple into a std::tuple or a std::pair, or into a container when a JavaScript array was sent as a tuple.
    template <typename T>
    static void decodeTuple(T& param, std::span<const std::byte>& data) {
        if constexpr (is_tuple_v<T> || is_pair_v<T>) {
            if (data.size() < 2u)
                throw std::runtime_error("Truncated tuple header");
            const auto tupleSize = static_cast<size_t>(data[1]);
            if (std::tuple_size_v<T> != tupleSize)
                throw std::runtime_error("Parameter is a " + std::to_string(std::tuple_size_v<T>) + " elements tuple but decoded tuple only has "
                                         + std::to_string(tupleSize) + " elements.");
            data = data.subspan(2);
            std::apply(
                [&](auto&... tupleArgs) {
                    ((decodeParameter(tupleArgs, data)), ...);
                },
                param);
        } else if constexpr (decodable_container<T>) {
            // A JavaScript array that is not marked as a list arrives as a tuple of at most 255 elements.
            if (data.size() < 2u)
                throw std::runtime_error("Truncated tuple header");
            const auto count = static_cast<size_t>(data[1]);
            data             = data.subspan(2);
            if (count > data.size())
                throw std::runtime_error("Tuple length exceeds the message");
            decodeListElements(param, count, data);
        } else
            throw std::runtime_error("Wrong parameter type : std::tuple expected");
    }

    /// Decodes a named structure from the tuple of its fields; a numeric field outside its declared bounds is refused.
    template <typename T>
    static void decodeStruct(T& param, std::span<const std::byte>& data) {
        const std::string name{bridge::structName<T>()};
        if (data.size() < 2u || static_cast<CodedType>(data[0]) != CodedType::tuple)
            throw std::runtime_error("Wrong parameter type: the tuple of the fields of " + name + " is expected");
        if (static_cast<std::size_t>(data[1]) != bridge::fieldCount<T>())
            throw std::runtime_error(name + " has " + std::to_string(bridge::fieldCount<T>()) + " fields but "
                                     + std::to_string(static_cast<std::size_t>(data[1])) + " were given");
        data = data.subspan(2);
        bridge::forEachField(param, [&](const auto& member, auto& value) {
            using Value = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::remove_cvref_t<decltype(member)>::bounded) {
                const auto refuse = [&] {
                    throw std::runtime_error("The field " + std::string(member.name) + " of " + name + " is outside its bounds");
                };
                // The number is checked as sent: its conversion could bring 10.9, or a float just above 10, within 1 to 10.
                // A float member also accepts the float nearest to a bound, which is what C++ itself sends for it.
                if (data.size() >= 1u + sizeof(double) && static_cast<CodedType>(data[0]) == CodedType::number) {
                    double sent;
                    std::copy_n(&data[1], sizeof(sent), reinterpret_cast<std::byte*>(&sent));
                    const double min = static_cast<double>(member.min), max = static_cast<double>(member.max);
                    const double low  = std::min(min, static_cast<double>(static_cast<Value>(member.min)));
                    const double high = std::max(max, static_cast<double>(static_cast<Value>(member.max)));
                    if (!(sent >= low && sent <= high))
                        refuse();
                }
                decodeParameter(value, data);
                // The bounds of a 64-bit integer may be finer than a double.
                if constexpr (std::is_integral_v<Value>)
                    if (value < member.min || value > member.max)
                        refuse();
            } else
                decodeParameter(value, data);
        });
    }

    /// Reads the header of the two-field tuple that carries a std::variant or a std::expected.
    static void readPairHeader(std::span<const std::byte>& data, const char* what) {
        if (data.size() < 2u || static_cast<CodedType>(data[0]) != CodedType::tuple || static_cast<std::size_t>(data[1]) != 2)
            throw std::runtime_error(std::string("Wrong parameter type: a tuple of two values is expected for a ") + what);
        data = data.subspan(2);
    }

    /// Decodes a std::variant from the index of its alternative and the value of that alternative.
    template <typename... Alternative>
    static void decodeVariant(std::variant<Alternative...>& param, std::span<const std::byte>& data) {
        readPairHeader(data, "std::variant");
        // The index is a whole number: a fraction is refused, never truncated into another alternative.
        double position{};
        decodeParameter(position, data);
        if (!(position >= 0) || position >= static_cast<double>(sizeof...(Alternative)) || std::trunc(position) != position)
            throw std::runtime_error("The index of a std::variant alternative is out of range");
        const auto index = static_cast<std::size_t>(position);
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            static_cast<void>(((I == index ? (decodeAlternative<I>(param, data), true) : false) || ...));
        }(std::index_sequence_for<Alternative...>{});
    }

    template <std::size_t I, typename Variant>
    static void decodeAlternative(Variant& param, std::span<const std::byte>& data) {
        std::variant_alternative_t<I, Variant> value{};
        decodeParameter(value, data);
        param.template emplace<I>(std::move(value));
    }

    /// Decodes a std::expected from whether it holds a value, then the value or the error.
    template <typename Value, typename Error>
    static void decodeExpected(std::expected<Value, Error>& param, std::span<const std::byte>& data) {
        readPairHeader(data, "std::expected");
        bool hasValue{};
        if (data.empty() || (static_cast<CodedType>(data[0]) != CodedType::booleanTrue && static_cast<CodedType>(data[0]) != CodedType::booleanFalse))
            throw std::runtime_error("Wrong parameter type: a std::expected starts with a boolean");
        decodeParameter(hasValue, data);
        if (!hasValue) {
            Error error{};
            decodeParameter(error, data);
            param = std::unexpected<Error>(std::move(error));
        } else if constexpr (std::is_void_v<Value>) {
            std::monostate nothing;
            decodeParameter(nothing, data);
            param.emplace();
        } else {
            Value value{};
            decodeParameter(value, data);
            param = std::move(value);
        }
    }

    /// Decodes a std::stack, a std::queue or a std::priority_queue from the elements of its container.
    template <typename Adaptor>
    static void decodeAdaptor(Adaptor& param, std::span<const std::byte>& data) {
        typename Adaptor::container_type container{};
        decodeParameter(container, data);
        if constexpr (priority_adaptor<Adaptor>)
            param = Adaptor(typename Adaptor::value_compare{}, std::move(container));
        else
            param = Adaptor(std::move(container));
    }

    /// Wire layout of a typed array: a smallArrayU8 carries a 1-byte count, every other code a 4-byte one.
    struct NumericArrayLayout {
        std::size_t   headerSize;
        std::uint32_t elementCount;
    };

    /// Validates the header against the element type Array holds and reports where its payload starts.
    template <typename Array>
    static NumericArrayLayout readNumericArrayHeader(std::span<const std::byte> data) {
        using Element         = std::remove_cv_t<numeric_array_element_t<Array>>;
        const auto type       = static_cast<CodedType>(data.front());
        const bool smallUint8 = type == CodedType::smallArrayU8;
        const bool matches    = smallUint8 ? numericArrayCode<Element>() == CodedType::arrayU8 : type == numericArrayCode<Element>();
        if (!matches)
            throw std::runtime_error("Typed array element type does not match its wire type");

        const std::size_t headerSize = smallUint8 ? 2 : 5;
        if (data.size() < headerSize)
            throw std::runtime_error("Truncated typed array header");

        std::uint32_t elementCount{};
        if (smallUint8)
            elementCount = static_cast<std::uint8_t>(data[1]);
        else
            std::memcpy(&elementCount, data.data() + 1, sizeof(elementCount));
        return {headerSize, elementCount};
    }

    template <std::size_t N>
    static void decodeBitset(std::bitset<N>& param, std::span<const std::byte>& data) {
        const auto [headerSize, elementCount] = readNumericArrayHeader<std::vector<std::uint8_t>>(data);
        constexpr auto byteCount              = N / 8 + (N % 8 != 0);
        if (elementCount != byteCount)
            throw std::runtime_error("Bitset length does not match typed array payload");
        if (data.size() - headerSize < byteCount)
            throw std::runtime_error("Truncated bitset payload");
        if constexpr (N % 8 != 0)
            if ((std::to_integer<unsigned>(data[headerSize + byteCount - 1]) >> (N % 8)) != 0)
                throw std::runtime_error("Nonzero bitset padding");
        if constexpr (N != 0)
            for (std::size_t i = 0; i < N; ++i)
                param[i] = (std::to_integer<unsigned>(data[headerSize + i / 8]) & (1u << (i % 8))) != 0;
        data = data.subspan(headerSize + byteCount);
    }

    template <typename Array>
    static void decodeNumericArray(Array& param, std::span<const std::byte>& data) {
        using Element                         = std::remove_cv_t<numeric_array_element_t<Array>>;
        const auto [headerSize, elementCount] = readNumericArrayHeader<Array>(data);

        if (elementCount > std::numeric_limits<std::size_t>::max() / sizeof(Element))
            throw std::runtime_error("Typed array byte size overflow");
        const auto byteCount = static_cast<std::size_t>(elementCount) * sizeof(Element);
        if (data.size() - headerSize < byteCount)
            throw std::runtime_error("Truncated typed array payload");

        if constexpr (is_vector_v<Array>)
            param.resize(elementCount);
        else if (param.size() != elementCount)
            throw std::runtime_error("Fixed-size array length does not match typed array payload");

        if (byteCount != 0)
            std::memcpy(param.data(), data.data() + headerSize, byteCount);
        data = data.subspan(headerSize + byteCount);
    }
};

/// Encodes a list of parameters : parameter 0 is the function name. Sent either by WebFront or by the JS Client
template <http::BuffersPolicyType Policy = http::DefaultBuffersPolicy>
class FunctionCall : public FunctionCallBase<FunctionCall<Policy>, Command::callFunction, Policy> {
    friend class MessageBase<FunctionCall<Policy>>;
    friend class FunctionCallBase<FunctionCall<Policy>, Command::callFunction, Policy>;
};

/// Encodes FunctionCall return values (or exceptions)
template <http::BuffersPolicyType Policy = http::DefaultBuffersPolicy>
class FunctionReturn : public FunctionCallBase<FunctionReturn<Policy>, Command::functionReturn, Policy> {
    friend class MessageBase<FunctionReturn<Policy>>;
    friend class FunctionCallBase<FunctionReturn<Policy>, Command::functionReturn, Policy>;
};

/// Encodes one value of the stream that answers a call
template <http::BuffersPolicyType Policy = http::DefaultBuffersPolicy>
class StreamItem : public FunctionCallBase<StreamItem<Policy>, Command::streamItem, Policy> {
    friend class MessageBase<StreamItem<Policy>>;
    friend class FunctionCallBase<StreamItem<Policy>, Command::streamItem, Policy>;
};

}  // namespace webfront::msg
