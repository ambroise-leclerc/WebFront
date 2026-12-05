// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-11-26
//
// WebFront — core
// Role: What an application registered and runs, kept for the inspectors (ADR-027, section 7): C++ functions, JavaScript calls, browsers.
// Thread: thread-safe | Alloc: heap-init
// LLM: internal; the counters are relaxed atomics on the call path, read the cost notes before adding work there

#pragma once

#include "Watches.hpp"
#include "weblink/Messages.hpp"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <typeinfo>
#include <utility>
#include <vector>

namespace webfront::inspect {

/// False in a distribution build (WEBFRONT_DISTRIBUTION): nothing is recorded there, and no call is counted.
#if defined(WEBFRONT_DISTRIBUTION) && WEBFRONT_DISTRIBUTION
inline constexpr bool introspection = false;
#else
inline constexpr bool introspection = true;
#endif

/// A signature is written in at most this many bytes; a longer one ends with "…".
inline constexpr std::size_t maxSignatureBytes = 512;
/// The names of the JavaScript functions that C++ calls are counted one by one up to this many; the calls of the names
/// that follow are counted together, so that an application that builds its names cannot grow the table without bound.
inline constexpr std::size_t maxJsFunctionNames = 1024;
/// A duration is measured while an inspector read the functions less than this long ago.
inline constexpr std::chrono::seconds timingWindow{5};

// --- TypeScript names ------------------------------------------------------------------------------------------

namespace detail {
template <typename T>
struct typescript_tuple : std::false_type { };

template <typename T>
[[nodiscard]] std::string typescriptName();

template <typename... T>
struct typescript_tuple<std::tuple<T...>> : std::true_type {
    static std::string write() {
        std::string text = "[";
        static_cast<void>(((text += (text.size() > 1 ? ", " : "") + typescriptName<T>()), ...));
        return text + "]";
    }
};
template <typename A, typename B>
struct typescript_tuple<std::pair<A, B>> : typescript_tuple<std::tuple<A, B>> { };

template <typename Element>
[[nodiscard]] constexpr std::string_view typedArrayName() noexcept {
    using E = std::remove_cv_t<Element>;
    if constexpr (std::is_same_v<E, float>)
        return "Float32Array";
    else if constexpr (std::is_same_v<E, double>)
        return "Float64Array";
    else if constexpr (sizeof(E) == 1)
        return std::is_signed_v<E> ? "Int8Array" : "Uint8Array";
    else if constexpr (sizeof(E) == 2)
        return std::is_signed_v<E> ? "Int16Array" : "Uint16Array";
    else if constexpr (sizeof(E) == 4)
        return std::is_signed_v<E> ? "Int32Array" : "Uint32Array";
    else
        return std::is_signed_v<E> ? "BigInt64Array" : "BigUint64Array";
}

/// `text` as a TypeScript string literal.
[[nodiscard]] inline std::string quoted(std::string_view text) {
    std::string literal = "\"";
    for (const char character : text) {
        const auto byte = static_cast<unsigned char>(character);
        if (character == '"' || character == '\\')
            literal += std::string{'\\', character};
        else if (byte < 0x20 || byte == 0x7f)
            literal += std::format("\\x{:02x}", byte);
        else
            literal += character;
    }
    return literal + '"';
}

/// Set while the types of the page's declarations are written: they tell a std::bitset from a container of bytes.
inline thread_local bool namingBitsets = false;

/// The members of a union, in parentheses when it is the element of an array.
[[nodiscard]] inline std::string parenthesized(std::string type) {
    return type.find('|') == std::string::npos ? type : '(' + std::move(type) + ')';
}

template <typename T>
struct typescript_variant : std::false_type { };
template <typename... T>
struct typescript_variant<std::variant<T...>> : std::true_type {
    /// A discriminated union: `[0, A] | [1, B]`, the index of the alternative first.
    static std::string write() {
        std::string text;
        std::size_t index = 0;
        static_cast<void>(((text += (index == 0 ? "" : " | ") + ("[" + std::to_string(index) + ", " + typescriptName<T>() + "]"), ++index), ...));
        return text;
    }
};

template <typename T>
[[nodiscard]] std::string typescriptName() {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_void_v<U>)
        return "void";
    else if constexpr (std::is_same_v<U, std::monostate>)
        return "null";
    else if constexpr (std::is_same_v<U, bool>)
        return "boolean";
    else if constexpr (std::is_arithmetic_v<U>)
        return "number";
    else if constexpr (std::is_convertible_v<U, std::string_view>)
        return "string";
    else if constexpr (msg::is_bitset_v<U>)
        return namingBitsets ? "WebFrontBitset" : "Uint8Array";
    else if constexpr (bridge::described<U>)
        return std::string{bridge::structName<U>()};
    else if constexpr (msg::is_optional_v<U>)
        return typescriptName<typename U::value_type>() + " | null";
    else if constexpr (typescript_variant<U>::value)
        return typescript_variant<U>::write();
    else if constexpr (msg::is_expected_v<U>)
        return "[true, " + (std::is_void_v<typename U::value_type> ? std::string{"null"} : typescriptName<typename U::value_type>()) + "] | [false, "
               + typescriptName<typename U::error_type>() + "]";
    else if constexpr (typescript_tuple<U>::value)
        return typescript_tuple<U>::write();
    else if constexpr (msg::container_adaptor<U>)
        return typescriptName<typename U::container_type>();
    else if constexpr (msg::mdspan_like<U>)
        return "[" + std::string{typedArrayName<typename U::element_type>()} + ", Uint32Array]";
    else if constexpr (msg::bridge_range<U>) {
        using Element = msg::bridge_range_element_t<U>;
        if constexpr (msg::is_numeric_array_element_v<Element>)
            return std::string{typedArrayName<Element>()};
        else if constexpr (msg::is_pair_v<Element>)
            // The entries of a map: the key is not constant for the page.
            return "[" + typescriptName<typename Element::first_type>() + ", " + typescriptName<typename Element::second_type>() + "][]";
        else
            return parenthesized(typescriptName<Element>()) + "[]";
    } else
        return "unknown";
}
}  // namespace detail

/// While alive, on this thread, a std::bitset is written `WebFrontBitset`: what wf bindings declares.
class BitsetNaming {
public:
    BitsetNaming() noexcept : previous(detail::namingBitsets) {
        detail::namingBitsets = true;
    }
    BitsetNaming(const BitsetNaming&)            = delete;
    BitsetNaming& operator=(const BitsetNaming&) = delete;
    ~BitsetNaming() {
        detail::namingBitsets = previous;
    }

private:
    bool previous;
};

/**
 * The TypeScript type that JavaScript gives or receives for the C++ type T on the bridge: `boolean`, `number`, `string`,
 * the typed array of a container of numbers (`Uint8Array` for a `std::bitset`, packed), `[A, B]` for a tuple or a pair,
 * `T[]` for a container of anything else (`[K, V][]` for a map), `T | null` for a `std::optional`, `[0, A] | [1, B]` for a
 * `std::variant`, `[true, T] | [false, E]` for a `std::expected`, `void`, and `unknown` for a type the bridge does not carry.
 */
template <typename T>
[[nodiscard]] std::string typescriptType() {
    return detail::typescriptName<T>();
}

/// The TypeScript declaration of one described structure, as a function that carries it needs it.
struct StructureDeclaration {
    std::string     name;
    std::type_index type;
    std::string     text;  // "/** bounds */\ntype Name = [...];\n", without `export`
};

namespace detail {
/// Appends the declarations of the described structures that T is or holds, each type once and after those it names.
template <typename T>
void declareStructures(std::vector<StructureDeclaration>& declared) {
    using U = std::remove_cvref_t<T>;
    if constexpr (bridge::described<U>) {
        const std::string     name{bridge::structName<U>()};
        const std::type_index type{typeid(U)};
        for (const auto& known : declared)
            if (known.type == type)
                return;
        // Marked before its members, which may hold the structure again (a node and its children); written after them.
        declared.push_back({name, type, {}});
        std::string fields, bounds;
        bridge::forEachMember<U>([&](const auto& member) {
            using Value = std::remove_cvref_t<decltype(std::declval<U&>().*(member.pointer))>;
            declareStructures<Value>(declared);
            fields += (fields.empty() ? "" : ", ") + std::string(member.name) + ": " + typescriptName<Value>();
            if constexpr (std::remove_cvref_t<decltype(member)>::bounded)
                bounds += (bounds.empty() ? "" : "; ") + std::string(member.name) + ": " + std::format("{} to {}", member.min, member.max);
        });
        std::erase_if(declared, [&](const auto& known) {
            return known.type == type;
        });
        declared.push_back({name, type, (bounds.empty() ? std::string{} : "/** " + bounds + " */\n") + "type " + name + " = [" + fields + "];\n"});
    } else if constexpr (msg::is_variant_v<U>) {
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            (declareStructures<std::variant_alternative_t<I, U>>(declared), ...);
        }(std::make_index_sequence<std::variant_size_v<U>>{});
    } else if constexpr (msg::is_expected_v<U>) {
        if constexpr (!std::is_void_v<typename U::value_type>)
            declareStructures<typename U::value_type>(declared);
        declareStructures<typename U::error_type>(declared);
    } else if constexpr (requires { typename U::value_type; }) {
        if constexpr (!std::same_as<std::remove_cvref_t<typename U::value_type>, U>)
            declareStructures<typename U::value_type>(declared);
    } else if constexpr (requires { std::tuple_size<U>::value; }) {
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            (declareStructures<std::tuple_element_t<I, U>>(declared), ...);
        }(std::make_index_sequence<std::tuple_size_v<U>>{});
    }
}

/// Refuses two structures of different types under one name.
inline void requireDistinctNames(const std::vector<StructureDeclaration>& declared) {
    std::map<std::string, std::type_index> names;
    for (const auto& structure : declared)
        if (names.try_emplace(structure.name, structure.type).first->second != structure.type)
            throw std::logic_error("Two described structures are named " + structure.name + ": give each its own name");
}
}  // namespace detail

/**
 * The TypeScript declarations of the described structures given and of those they hold: a labelled tuple each, since a
 * structure crosses the bridge as the tuple of its fields. The bounds of numeric fields are written in the comment.
 * Name every structure of a .d.ts file in one call, so that a shared one is declared once.
 *
 *     // speed: 1 to 10
 *     export type Settings = [speed: number, title: string];
 */
template <typename... T>
    requires(bridge::described<T> && ...)
[[nodiscard]] std::string typescriptDeclaration() {
    std::vector<StructureDeclaration> declared;
    (detail::declareStructures<T>(declared), ...);
    detail::requireDistinctNames(declared);
    std::string text;
    for (const auto& structure : declared) {
        // After the comment of the bounds, when there is one.
        const auto line = structure.text.starts_with("/**") ? structure.text.find('\n') + 1 : 0;
        text           += structure.text.substr(0, line) + "export " + structure.text.substr(line);
    }
    return text;
}

/// The signature of a function as a page declares it: `(a: number, b: string) => Promise<string>`. A call from JavaScript
/// always returns a Promise, also for a function that returns nothing; a `streamed` one is read with cppStream, whose call
/// gives the iterable itself.
[[nodiscard]] inline std::string typescriptWholeSignature(const std::vector<std::string>& parameters, std::string_view result, bool streamed = false) {
    std::string text = "(";
    for (std::size_t i = 0; i < parameters.size(); ++i) {
        if (i != 0)
            text += ", ";
        // a, b, ... z, then a1, b1, ...: a name the declaration needs and the C++ signature does not give
        text += static_cast<char>('a' + i % 26);
        if (i >= 26)
            text += std::to_string(i / 26);
        text += ": " + parameters[i];
    }
    if (streamed)
        return text + ") => AsyncIterable<" + std::string(result) + ">";
    return text + ") => Promise<" + std::string(result) + ">";
}

/// typescriptWholeSignature(), cut to what the inspectors show.
[[nodiscard]] inline std::string typescriptSignature(const std::vector<std::string>& parameters, std::string_view result, bool streamed = false) {
    return boundedText(typescriptWholeSignature(parameters, result, streamed), maxSignatureBytes);
}

// --- Numbers of a page -----------------------------------------------------------------------------------------

namespace detail {
/// A cursor or a count given by a page: a whole number from 0 to 2^53, else std::invalid_argument.
[[nodiscard]] inline std::uint64_t pageNumber(double value, std::string_view what) {
    if (!std::isfinite(value) || value < 0 || value > maxExactNumber || std::trunc(value) != value)
        throw std::invalid_argument("The inspectors' " + std::string(what) + " must be a whole number from 0 to 2^53");
    return static_cast<std::uint64_t>(value);
}

/// The bytes an encoded string takes at most: its header (a 16-bit length for these bounded texts) and its bytes.
[[nodiscard]] constexpr std::size_t encodedText(std::size_t bytes) noexcept {
    return 3 + bytes;
}
inline constexpr std::size_t encodedNumber = 9;
inline constexpr std::size_t encodedTuple  = 2;
/// What a page may give to its rows: the budget without the answer's header.
[[nodiscard]] constexpr std::size_t rowsRoom(std::size_t budget) noexcept {
    return budget > responseHeaderBytes ? budget - responseHeaderBytes : 0;
}
}  // namespace detail

// --- C++ functions ---------------------------------------------------------------------------------------------

/**
 * @brief Whether the durations of the calls are measured: only while an inspector reads the functions, so that an
 * application nobody inspects reads no clock on a call. A read opens the gate for timingWindow; the first call after the
 * window, which reads the clock anyway, closes it.
 */
class TimingGate {
public:
    using Clock = std::chrono::steady_clock;

    /// An inspector read the functions: the calls are timed for `window` from now.
    void observe(Clock::duration window = timingWindow) noexcept {
        until.store((Clock::now() + window).time_since_epoch().count(), std::memory_order_relaxed);
        open.store(true, std::memory_order_relaxed);
    }

    /// The start of a call to time, or nothing when no inspector is reading: one relaxed load in that case.
    [[nodiscard]] std::optional<Clock::time_point> begin() noexcept {
        if (!open.load(std::memory_order_relaxed))
            return std::nullopt;
        const auto now = Clock::now();
        if (now.time_since_epoch().count() > until.load(std::memory_order_relaxed)) {
            // A read that opens the gate at this very moment may be undone: its next read, a period later, opens it again.
            open.store(false, std::memory_order_relaxed);
            return std::nullopt;
        }
        return now;
    }

    [[nodiscard]] bool isOpen() const noexcept {
        return open.load(std::memory_order_relaxed);
    }

private:
    std::atomic<bool>       open{false};
    std::atomic<Clock::rep> until{0};
};

/// What is kept of one registered C++ function: what it is, and what happened to its calls. Owned by its handler: the
/// record of a function that is released (a space's, with its space) goes with it.
struct FunctionRecord {
    std::uint64_t               id = 0;
    std::string                 name;                 // as it was registered
    std::string                 label;                // the name as the inspectors show it (boundedText)
    std::string                 signature;            // TypeScript, bounded
    std::string                 location;             // "file:line" of the registration, bounded
    std::string                 scope;                // the path of the space that owns it, empty for the application's
    bool                        takesCaller = false;  // its first parameter is the calling UI
    bool                        deferred    = false;  // it returns a sender (a ResultTask): the answer comes when it completes
    std::shared_ptr<TimingGate> gate;
    // For the declarations written for the page (wf bindings): set before the record is published, read only afterwards.
    std::string                       wholeSignature;
    std::vector<StructureDeclaration> structures;

    std::atomic<std::uint64_t> calls{0};
    std::atomic<std::uint64_t> failures{0};

    /// The durations measured so far, read as one state: their number, their sum and the longest.
    struct Durations {
        std::uint64_t count            = 0;
        std::uint64_t totalNanoseconds = 0;
        std::uint64_t maxNanoseconds   = 0;
    };

    /// The record itself, kept alive: what a call answered later holds until its answer, so that its measure outlives a
    /// function released meanwhile without keeping that function registered. Null once the record is being destroyed.
    [[nodiscard]] std::shared_ptr<FunctionRecord> keep() const noexcept {
        return storage.lock();
    }

    /// A call failed: counted, and its message kept, bounded and made visible. Never throws.
    void fail(std::string_view message) noexcept {
        failures.fetch_add(1, std::memory_order_relaxed);
        try {
            auto             text = boundedText(message);
            std::scoped_lock lock{errorMutex};
            error = std::move(text);
        } catch (...) { }  // without memory for the message, the count alone tells the failure
    }

    /// A call was timed. Only the calls made while an inspector reads come here: the lock is not on the path of the others.
    void timed(TimingGate::Clock::duration duration) noexcept {
        const auto nanoseconds = static_cast<std::uint64_t>(std::max<std::int64_t>(0, std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count()));
        std::scoped_lock lock{durationMutex};
        ++measured.count;
        measured.totalNanoseconds += nanoseconds;
        measured.maxNanoseconds    = std::max(measured.maxNanoseconds, nanoseconds);
    }

    [[nodiscard]] Durations durations() const {
        std::scoped_lock lock{durationMutex};
        return measured;
    }

    [[nodiscard]] std::string lastError() const {
        std::scoped_lock lock{errorMutex};
        return error;
    }

private:
    friend class FunctionRegistry;
    std::weak_ptr<FunctionRecord> storage;  // set by the registry that created the record
    mutable std::mutex            errorMutex;
    std::string                   error;
    mutable std::mutex            durationMutex;
    Durations                     measured;
};

/**
 * @brief One call of a registered function: counted when it starts, timed until it ends when an inspector is reading.
 * Without a record (a distribution build, a function of WebFront's own inspectors) it does nothing. Move-only, so that a
 * call answered later carries it to its answer.
 */
class CallMeasure {
public:
    CallMeasure() = default;
    /// A call that ends before its handler returns: the handler owns the record meanwhile, and the measure shares nothing
    /// (no reference count is touched on the call path).
    explicit CallMeasure(FunctionRecord* function) noexcept : record(function) {
        begin();
    }
    /// A call answered later: the measure keeps the record until the answer, even if the function is released meanwhile.
    explicit CallMeasure(std::shared_ptr<FunctionRecord> function) noexcept : record(function.get()), owner(std::move(function)) {
        begin();
    }
    CallMeasure(CallMeasure&& other) noexcept
        : record(std::exchange(other.record, nullptr)), owner(std::move(other.owner)), start(std::exchange(other.start, std::nullopt)) { }
    CallMeasure& operator=(CallMeasure&& other) noexcept {
        if (this != &other) {
            finish();
            record = std::exchange(other.record, nullptr);
            owner  = std::move(other.owner);
            start  = std::exchange(other.start, std::nullopt);
        }
        return *this;
    }
    CallMeasure(const CallMeasure&)            = delete;
    CallMeasure& operator=(const CallMeasure&) = delete;
    ~CallMeasure() {
        finish();
    }

    /// The call failed with this message (an exception's, or what stopped it).
    void failed(std::string_view message) const noexcept {
        if (record)
            record->fail(message);
    }

private:
    void begin() noexcept {
        if (!record)
            return;
        record->calls.fetch_add(1, std::memory_order_relaxed);
        if (record->gate)
            start = record->gate->begin();
    }

    void finish() noexcept {
        if (record && start)
            record->timed(TimingGate::Clock::now() - *start);
        record = nullptr;
        owner.reset();
        start.reset();
    }

    FunctionRecord*                              record = nullptr;
    std::shared_ptr<FunctionRecord>              owner;
    std::optional<TimingGate::Clock::time_point> start;
};

/// A registered function as the application reads it (BasicWF::registeredFunctions): a copy, taken at one moment.
struct FunctionInfo {
    std::uint64_t            id = 0;
    std::string              name;   // exactly as it was registered
    std::string              label;  // the name as the inspectors show it: control characters visible, 256 bytes at most
    std::string              signature;
    std::string              location;
    std::string              scope;
    bool                     takesCaller = false;
    bool                     deferred    = false;
    std::uint64_t            calls       = 0;
    std::uint64_t            failures    = 0;
    std::string              lastError;
    std::uint64_t            timedCalls = 0;
    std::chrono::nanoseconds totalDuration{0};
    std::chrono::nanoseconds maxDuration{0};
};

/// The bits of a function's flags, in a row of webfront.inspector.functions.
namespace function_flag {
inline constexpr unsigned takesCaller = 1;  // receives the calling UI: it can check ui.isLocalClient() (ADR-027, section 2)
inline constexpr unsigned deferred    = 2;  // answers when the sender it returned completes
inline constexpr unsigned timed       = 4;  // at least one of its calls was timed: the durations mean something
}  // namespace function_flag

/// A function as webfront.inspector.functions describes it: (identifier, name, signature, "file:line", space, flags,
/// calls, failures, last error, mean duration in milliseconds, longest duration in milliseconds).
using FunctionRow = std::tuple<double, std::string, std::string, std::string, std::string, double, double, double, std::string, double, double>;
/// A page of functions: (rows, next). `next` is the cursor of the following page, 0 at the end.
using FunctionPage = std::tuple<std::vector<FunctionRow>, double>;

namespace detail {
/// The JavaScript functions expected of the page, nested at the dots of their names: a member is a function, a namespace,
/// or both.
struct JsNamespace {
    std::string                        signature;
    std::map<std::string, JsNamespace> members;

    void insert(std::string_view name, const std::string& function) {
        const auto dot   = name.find('.');
        auto&      child = members[std::string(name.substr(0, dot))];
        if (dot == std::string_view::npos)
            child.signature = function;
        else
            child.insert(name.substr(dot + 1), function);
    }

    void write(std::string& text, const std::string& indent) const {
        for (const auto& [name, member] : members) {
            text += indent + detail::quoted(name) + ": ";
            if (member.members.empty()) {
                text += member.signature + ";\n";
                continue;
            }
            if (!member.signature.empty())
                text += "(" + member.signature + ") & ";
            text += "{\n";
            member.write(text, indent + "    ");
            text += indent + "};\n";
        }
    }
};
}  // namespace detail

/// The signature of a function expected of the page: the page receives the C++ arguments and answers the result, or a
/// Promise of it; the answer to an untyped call is not read.
[[nodiscard]] inline std::string typescriptExpectedSignature(const std::vector<std::string>& parameters, std::string_view result) {
    const auto whole = typescriptWholeSignature(parameters, {});
    const auto head  = whole.substr(0, whole.rfind(" => ") + 4);
    return head + (result == "void" ? std::string{"unknown"} : "WebFrontResult<" + std::string(result) + ">");
}

/**
 * @brief The C++ functions of an application, as cppFunction registered them. A record lives as long as its handler: the
 * registry only lists those that still do. Thread-safe.
 */
class FunctionRegistry {
public:
    /**
     * Prepares the record of a function about to be registered, without listing it: its registration is the pointer
     * returned, which the function's handler keeps, and publish() lists it once the registration is accepted. The record
     * leaves the table when that registration is released, whether or not an inspector ever reads (an application that
     * creates and destroys spaces does not grow the table), even while a call answered later still holds the record
     * through keep(): what is listed is what is registered.
     */
    [[nodiscard]] std::shared_ptr<FunctionRecord>
    prepare(std::string_view name, std::string signature, bool takesCaller, bool deferred, const std::source_location& location, std::string_view scope = {}) {
        auto data          = std::make_shared<FunctionRecord>();
        data->storage      = data;
        data->name         = std::string(name);
        data->label        = boundedText(name);
        data->signature    = std::move(signature);
        data->location     = locationText(location);
        data->scope        = std::string(scope);
        data->takesCaller  = takesCaller;
        data->deferred     = deferred;
        data->gate         = gate;
        auto* const record = data.get();
        return std::shared_ptr<FunctionRecord>(record, [data = std::move(data), weak = std::weak_ptr(table)](FunctionRecord* released) {
            if (const auto owner = weak.lock()) {
                std::scoped_lock lock{owner->mutex};
                owner->entries.erase(released->id);
            }
        });
    }

    /// Lists a prepared record: the registration it describes was accepted. It gets its identifier now.
    void publish(const std::shared_ptr<FunctionRecord>& registration) {
        std::scoped_lock lock{table->mutex};
        if (registration->id != 0)
            return;
        registration->id = table->nextId++;
        table->entries.emplace(registration->id, registration);
    }

    /// Prepares and lists a record at once.
    [[nodiscard]] std::shared_ptr<FunctionRecord>
    add(std::string_view name, std::string signature, bool takesCaller, bool deferred, const std::source_location& location, std::string_view scope = {}) {
        auto registration = prepare(name, std::move(signature), takesCaller, deferred, location, scope);
        publish(registration);
        return registration;
    }

    /// The entries of the table: the functions registered now, and those being released at this very moment.
    [[nodiscard]] std::size_t size() const {
        std::scoped_lock lock{table->mutex};
        return table->entries.size();
    }

    /// The functions that are still registered, in the order of their registration.
    [[nodiscard]] std::vector<FunctionInfo> list() const {
        std::vector<FunctionInfo> functions;
        for (const auto& record : alive(0))
            functions.push_back(snapshot(*record));
        return functions;
    }

    /**
     * Declares a JavaScript function that C++ expects of the page: its dotted name and its signature, `(a: number) =>
     * WebFrontResult<string>`, as bindings() writes it in `interface JsFunctions`. Declaring again with the same signature
     * does nothing; another signature, or a name the bridge cannot resolve (an empty component, `webfront.*`,
     * `wfBind.*`) throws std::invalid_argument. A declaration lasts as long as the registry.
     */
    void expect(std::string_view name, std::string signature, std::vector<StructureDeclaration> carried = {}) {
        if (name.empty() || name.starts_with('.') || name.ends_with('.') || name.find("..") != std::string_view::npos || name.starts_with("webfront.")
            || name.starts_with("wfBind."))
            throw std::invalid_argument("Not the name of a JavaScript function of the application: '" + std::string(name) + "'");
        std::scoped_lock lock{table->mutex};
        const auto [entry, added] = table->expected.try_emplace(std::string(name), Expected{signature, std::move(carried)});
        if (!added && entry->second.signature != signature)
            throw std::invalid_argument("The JavaScript function '" + std::string(name) + "' is already expected with another signature");
    }

    /**
     * The TypeScript declarations of the functions registered now, for the page's own project (`wf bindings`): the
     * structures they carry, `interface CppFunctions`, `interface SpaceFunctions` and the type of `webFront`. The text
     * depends only on what is registered: names are sorted, and nothing of the run (date, order, place) is written.
     * The JavaScript functions declared with expect() follow in `interface JsFunctions`, nested at the dots of their names.
     * The functions of WebFront (`webfront.*`) are left out. Throws std::logic_error for two structures of one name.
     */
    [[nodiscard]] std::string bindings() const {
        // The functions of the application, and those of each family of spaces under the prefix its spaces share.
        std::map<std::string, std::set<std::string>>                        functions;
        std::map<std::string, std::map<std::string, std::set<std::string>>> spaces;
        std::vector<StructureDeclaration>                                   structures;
        for (const auto& record : alive(0)) {
            if (record->name.starts_with("webfront."))
                continue;
            (record->scope.empty() ? functions : spaces[familyOf(record->scope)])[record->name].insert(record->wholeSignature);
            for (const auto& structure : record->structures)
                if (std::ranges::none_of(structures, [&](const auto& known) {
                        return known.type == structure.type;
                    }))
                    structures.push_back(structure);
        }
        std::map<std::string, Expected, std::less<>> expected;
        {
            std::scoped_lock lock{table->mutex};
            expected = table->expected;
        }
        for (const auto& [name, function] : expected)
            for (const auto& structure : function.structures)
                if (std::ranges::none_of(structures, [&](const auto& known) {
                        return known.type == structure.type;
                    }))
                    structures.push_back(structure);
        detail::requireDistinctNames(structures);
        for (const auto& structure : structures)
            if (structure.name.starts_with("WebFront") || structure.name == "CppFunctions" || structure.name == "SpaceFunctions"
                || structure.name == "SpacePageFunctions" || structure.name == "JsFunctions")
                throw std::logic_error("A described structure cannot be named " + structure.name + ": wf bindings declares that name itself");
        std::ranges::sort(structures, {}, &StructureDeclaration::name);

        std::string text = "// Written by `wf bindings` from the C++ functions the application registers. Do not edit.\n";
        for (const auto& structure : structures)
            text += "\n" + structure.text;
        const auto writeEntries = [&text](const auto& entries, std::string_view indent) {
            for (const auto& [function, signatures] : entries) {
                // Spaces may register one name with several signatures: an intersection of functions is callable as each.
                std::string type;
                for (const auto& signature : signatures)
                    type += (type.empty() ? "" : " & ") + ("WebFrontCall<" + signature + ">");
                text += std::string(indent) + detail::quoted(function) + ": " + type + ";\n";
            }
        };
        text += "\ninterface CppFunctions {\n";
        writeEntries(functions, "    ");
        text += "}\n";
        if (!spaces.empty()) {
            text += "\ninterface SpaceFunctions {\n";
            for (const auto& [family, entries] : spaces) {
                text += "    " + detail::quoted(family) + ": {\n";
                writeEntries(entries, "        ");
                text += "    };\n";
            }
            text += "}\n";
        }
        if (!expected.empty()) {
            // The page resolves "chart.draw" as window.chart.draw: the table nests at the dots, so that
            // `Object.assign(window, {...} satisfies JsFunctions)` checks what it installs.
            detail::JsNamespace root;
            for (const auto& [name, function] : expected)
                root.insert(name, function.signature);
            text += "\ninterface JsFunctions {\n";
            root.write(text, "    ");
            text += "}\n";
        }
        // What webFront.list() returns is not an array: an argument that is a list takes it, a plain short array, a Set,
        // or a Map for entries. Each helper is named only when a signature needs it, so that a project need not know the
        // library types of what it does not use. A std::bitset takes its packed Uint8Array and nothing else.
        const bool lists   = text.find("[]") != std::string::npos;
        const bool numbers = text.find("Array") != std::string::npos;
        const bool bitsets = text.find("WebFrontBitset") != std::string::npos;
        text              += "\ndeclare const webFrontList: unique symbol;\n"
                             "\ninterface WebFrontList<T> {\n"
                             "    readonly [webFrontList]: T;\n"
                             "}\n";
        if (bitsets)
            text += "\ndeclare const webFrontBitset: unique symbol;\n"
                    "\ninterface WebFrontBitset extends Uint8Array {\n"
                    "    readonly [webFrontBitset]?: true;\n"
                    "}\n";
        if (lists)
            text += "\ntype WebFrontEntries<E> = E extends readonly [infer K, infer V] ? ReadonlyMap<WebFrontInput<K>, WebFrontInput<V>> : never;\n";
        // The bridge encodes no lone bigint: the numbers of a list or of a plain array are numbers, for 64 bits too.
        text += "\ntype WebFrontInput<T> = T extends ArrayBufferView\n    ? ";
        if (bitsets)
            text += "typeof webFrontBitset extends keyof T ? Uint8Array : ";
        text += "T | WebFrontList<number> | readonly number[]";
        if (numbers || lists)
            text += " | ReadonlySet<number>";
        text += "\n"
                "    : T extends readonly unknown[]\n"
                "        ? { [K in keyof T]: WebFrontInput<T[K]> }\n"
                "            | (number extends T[\"length\"]\n"
                "                ? WebFrontList<WebFrontInput<T[number]>>";
        if (lists)
            text += " | ReadonlySet<WebFrontInput<T[number]>> | WebFrontEntries<T[number]>";
        text += "\n"
                "                : never)\n"
                "        : T;\n"
                "\ntype WebFrontCall<F> = F extends (...args: infer A) => infer R ? (...args: { [K in keyof A]: WebFrontInput<A[K]> }) => R : never;\n";
        // A page of a space sees its functions before the application's: it states so by the type it gives webFront.
        if (!spaces.empty())
            text += "\ntype SpacePageFunctions<S extends keyof SpaceFunctions> = SpaceFunctions[S] & Omit<CppFunctions, keyof SpaceFunctions[S]>;\n";
        // What a function of the page may answer: its value, or a Promise of it.
        if (text.contains("=> WebFrontResult<"))
            text += "\ntype WebFrontResult<T> = WebFrontInput<T> | Promise<WebFrontInput<T>>;\n";
        const bool streams = text.contains("=> AsyncIterable<");
        if (streams)
            text += "\ntype WebFrontStreams<F> = { [K in keyof F]: F[K] extends (...args: never[]) => AsyncIterable<unknown> ? K : never }[keyof F];\n"
                    "type WebFrontAnswers<F> = { [K in keyof F]: F[K] extends (...args: never[]) => Promise<unknown> ? K : never }[keyof F];\n";
        text                           += "\ninterface WebFrontBridge" + std::string(spaces.empty() ? "" : "<Functions = CppFunctions>") + " {\n";
        const std::string functionTable = spaces.empty() ? "CppFunctions" : "Functions";
        text                           += "    readonly ready: Promise<void>;\n"
                                          "    readonly bound: Promise<void>;\n"
                                          "    cppFunction<K extends "
                                          + (streams ? "WebFrontAnswers<" + functionTable + ">" : "keyof " + functionTable)
                                          + ">(name: K, options?: { signal?: AbortSignal; timeout?: number }): " + functionTable + "[K];\n"
                                          + (streams ? "    cppStream<K extends WebFrontStreams<" + functionTable
                                                           + ">>(name: K, options?: { signal?: AbortSignal; latest?: boolean }): " + functionTable + "[K];\n"
                                                     : std::string{})
                                          + "    defaultTimeout: number;\n"
                                            "    list<T>(items: readonly T[]): WebFrontList<T>;\n"
                                            "}\n"
                                            "\ndeclare const webFront: WebFrontBridge;\n";
        return text;
    }

    /// The prefix of the family of the space at `scope` ("/room/a/" gives "/room/"): what the spaces of a family share,
    /// whichever of them exist when the declarations are written.
    [[nodiscard]] static std::string familyOf(std::string_view scope) {
        if (scope.ends_with('/'))
            scope.remove_suffix(1);
        const auto slash = scope.rfind('/');
        return std::string{scope.substr(0, slash == std::string_view::npos ? 0 : slash + 1)};
    }

    /// The function registered under that name (and in that space), if it still is.
    [[nodiscard]] std::optional<FunctionInfo> find(std::string_view name, std::string_view scope = {}) const {
        for (const auto& record : alive(0))
            if (record->name == name && record->scope == scope)
                return snapshot(*record);
        return std::nullopt;
    }

    /**
     * The page that webfront.inspector.functions(after, count) answers: the functions whose identifier is greater than
     * `after`, in the order of the identifiers, at most `count` (1 000 at most) and as many as fit `budget` bytes. Reading
     * it tells that an inspector is open: the calls are timed for timingWindow. Throws std::invalid_argument for a number
     * that is not a whole number from 0 to 2^53.
     */
    [[nodiscard]] FunctionPage page(double after, double count, std::size_t budget) const {
        const auto from   = detail::pageNumber(after, "cursor");
        const auto wanted = std::min<std::uint64_t>(detail::pageNumber(count, "count"), maxPageCount);
        const auto room   = detail::rowsRoom(budget);
        gate->observe();
        std::vector<FunctionRow> rows;
        std::size_t              used = 0;
        std::uint64_t            last = 0;
        bool                     more = false;
        for (const auto& record : alive(from)) {
            // The row first, then its cost: what is counted is what is sent (a path made visible is longer than it was).
            auto       shown = row(snapshot(*record));
            const auto bytes = encodedSize(shown);
            if (rows.size() == wanted || used + bytes > room) {
                more = true;
                break;
            }
            used += bytes;
            last  = record->id;
            rows.push_back(std::move(shown));
        }
        return {std::move(rows), more && last != 0 ? static_cast<double>(last) : 0.0};
    }

    /// Opens or closes the timing as a read of the functions does, for `window` (a test closes it with a negative one).
    void observe(TimingGate::Clock::duration window = timingWindow) noexcept {
        gate->observe(window);
    }

    [[nodiscard]] bool timing() const noexcept {
        return gate->isOpen();
    }

    /// The largest number of bytes a row takes encoded: a page of one always fits minPageBytes.
    static constexpr std::size_t maxRowBytes = detail::encodedTuple + 6 * detail::encodedNumber + 4 * detail::encodedText(maxTextBytes)
                                               + detail::encodedText(maxSignatureBytes);
    static_assert(maxRowBytes + responseHeaderBytes <= minPageBytes);

    [[nodiscard]] static FunctionRow row(const FunctionInfo& info) {
        const auto milliseconds = [](std::chrono::nanoseconds duration) {
            return std::chrono::duration<double, std::milli>(duration).count();
        };
        const unsigned flags = (info.takesCaller ? function_flag::takesCaller : 0u) | (info.deferred ? function_flag::deferred : 0u)
                               | (info.timedCalls != 0 ? function_flag::timed : 0u);
        const double   mean  = info.timedCalls != 0 ? milliseconds(info.totalDuration) / static_cast<double>(info.timedCalls) : 0.0;
        return {static_cast<double>(info.id),
                info.label,
                info.signature,
                info.location,
                boundedText(info.scope),
                static_cast<double>(flags),
                static_cast<double>(info.calls),
                static_cast<double>(info.failures),
                info.lastError,
                mean,
                milliseconds(info.maxDuration)};
    }

private:
    /// The records still owned by a handler whose identifier is greater than `after`. One being released at this moment
    /// is skipped: its release removes its entry.
    [[nodiscard]] std::vector<std::shared_ptr<FunctionRecord>> alive(std::uint64_t after) const {
        std::vector<std::shared_ptr<FunctionRecord>> records;
        {
            std::scoped_lock lock{table->mutex};
            // Room first: once a registration is held here, nothing may throw under the lock, since releasing what
            // would then be its last owner takes this same lock.
            records.reserve(table->entries.size());
            for (auto entry = table->entries.upper_bound(after); entry != table->entries.end(); ++entry)
                if (auto record = entry->second.lock())
                    records.push_back(std::move(record));
        }
        return records;  // released, if these were the last owners, outside the table's lock
    }

    [[nodiscard]] static FunctionInfo snapshot(const FunctionRecord& record) {
        FunctionInfo info;
        info.id              = record.id;
        info.name            = record.name;
        info.label           = record.label;
        info.signature       = record.signature;
        info.location        = record.location;
        info.scope           = record.scope;
        info.takesCaller     = record.takesCaller;
        info.deferred        = record.deferred;
        info.calls           = record.calls.load(std::memory_order_relaxed);
        info.failures        = record.failures.load(std::memory_order_relaxed);
        info.lastError       = record.lastError();
        const auto durations = record.durations();
        info.timedCalls      = durations.count;
        info.totalDuration   = std::chrono::nanoseconds{static_cast<std::int64_t>(durations.totalNanoseconds)};
        info.maxDuration     = std::chrono::nanoseconds{static_cast<std::int64_t>(durations.maxNanoseconds)};
        return info;
    }

    /// An upper bound of the encoded size of a row, from the texts it holds.
    [[nodiscard]] static std::size_t encodedSize(const FunctionRow& shown) noexcept {
        return detail::encodedTuple + 6 * detail::encodedNumber + detail::encodedText(std::get<1>(shown).size())
               + detail::encodedText(std::get<2>(shown).size()) + detail::encodedText(std::get<3>(shown).size())
               + detail::encodedText(std::get<4>(shown).size()) + detail::encodedText(std::get<8>(shown).size());
    }

    /// A JavaScript function declared with expect().
    struct Expected {
        std::string                       signature;
        std::vector<StructureDeclaration> structures;
    };

    /// Shared with the records, which remove their own entry and may outlive the registry.
    struct Table {
        std::mutex                                             mutex;
        std::map<std::uint64_t, std::weak_ptr<FunctionRecord>> entries;
        std::uint64_t                                          nextId = 1;
        std::map<std::string, Expected, std::less<>>           expected;
    };
    std::shared_ptr<TimingGate> gate  = std::make_shared<TimingGate>();
    std::shared_ptr<Table>      table = std::make_shared<Table>();
};

// --- JavaScript functions called by C++ ------------------------------------------------------------------------

/// The calls C++ made to one JavaScript function, and those of its typed calls that failed.
struct JsCallCounter {
    std::uint64_t              id = 0;
    std::string                label;
    std::atomic<std::uint64_t> calls{0};
    std::atomic<std::uint64_t> failures{0};

    void called() noexcept {
        calls.fetch_add(1, std::memory_order_relaxed);
    }
    void failed() noexcept {
        failures.fetch_add(1, std::memory_order_relaxed);
    }
};

/// A JavaScript function as webfront.inspector.jsFunctions describes it: (identifier, name, calls, failures of the typed calls).
using JsFunctionRow = std::tuple<double, std::string, double, double>;
/// A page of JavaScript functions: (rows, next).
using JsFunctionPage = std::tuple<std::vector<JsFunctionRow>, double>;

/**
 * @brief The JavaScript functions that C++ called (jsFunction, typed or not, jsFunctionSender, broadcast), by name. It exists
 * only once the developer environment enabled the inspectors: before, and in a distribution build, no call is counted.
 * A broadcast counts once, whatever the number of browsers it reaches. Thread-safe.
 */
class JsCallRegistry {
public:
    /// The counter of that name, created at its first call. Past maxJsFunctionNames names, the counter of all the others.
    [[nodiscard]] std::shared_ptr<JsCallCounter> counter(std::string_view name) {
        {
            std::shared_lock lock{mutex};
            if (const auto found = byName.find(name); found != byName.end())
                return found->second;
        }
        std::unique_lock lock{mutex};
        if (const auto found = byName.find(name); found != byName.end())
            return found->second;
        if (byName.size() >= maxJsFunctionNames) {
            if (!others)
                others = append("(other names)");
            return others;
        }
        auto created = append(boundedText(name));
        byName.emplace(std::string(name), created);
        return created;
    }

    /// The page that webfront.inspector.jsFunctions(after, count) answers, as FunctionRegistry::page.
    [[nodiscard]] JsFunctionPage page(double after, double count, std::size_t budget) const {
        const auto                 from   = detail::pageNumber(after, "cursor");
        const auto                 wanted = std::min<std::uint64_t>(detail::pageNumber(count, "count"), maxPageCount);
        const auto                 room   = detail::rowsRoom(budget);
        std::vector<JsFunctionRow> rows;
        std::size_t                used = 0;
        std::uint64_t              last = 0;
        bool                       more = false;
        std::shared_lock           lock{mutex};
        for (std::size_t index = static_cast<std::size_t>(std::min<std::uint64_t>(from, byId.size())); index < byId.size(); ++index) {
            const auto& entry = *byId[index];
            const auto  bytes = detail::encodedTuple + 3 * detail::encodedNumber + detail::encodedText(entry.label.size());
            if (rows.size() == wanted || used + bytes > room) {
                more = true;
                break;
            }
            used += bytes;
            last  = entry.id;
            rows.emplace_back(static_cast<double>(entry.id),
                              entry.label,
                              static_cast<double>(entry.calls.load(std::memory_order_relaxed)),
                              static_cast<double>(entry.failures.load(std::memory_order_relaxed)));
        }
        return {std::move(rows), more && last != 0 ? static_cast<double>(last) : 0.0};
    }

    [[nodiscard]] std::size_t size() const {
        std::shared_lock lock{mutex};
        return byId.size();
    }

private:
    std::shared_ptr<JsCallCounter> append(std::string label) {
        auto created   = std::make_shared<JsCallCounter>();
        created->id    = byId.size() + 1;
        created->label = std::move(label);
        byId.push_back(created);
        return created;
    }

    mutable std::shared_mutex                                          mutex;
    std::map<std::string, std::shared_ptr<JsCallCounter>, std::less<>> byName;
    std::vector<std::shared_ptr<JsCallCounter>>                        byId;  // the identifier is the rank, from 1
    std::shared_ptr<JsCallCounter>                                     others;
};

/**
 * @brief Where the bridge's call objects find the counters of an application: empty until the developer environment
 * enables the inspectors, then the registry for good. Shared with the call objects, so that one built before the
 * environment was mounted counts the calls it starts afterwards, and one that outlives the application reads nothing freed.
 */
class JsCallSource {
public:
    /// Creates the registry, once; the calls made from now on are counted.
    std::shared_ptr<JsCallRegistry> enable() {
        std::scoped_lock lock{mutex};
        if (!owned) {
            owned = std::make_shared<JsCallRegistry>();
            active.store(owned.get(), std::memory_order_release);
        }
        return owned;
    }

    /// The counter of that name, null while nothing counts: one atomic load in that case.
    [[nodiscard]] std::shared_ptr<JsCallCounter> counter(std::string_view name) const {
        if (auto* registry = active.load(std::memory_order_acquire))
            return registry->counter(name);
        return nullptr;
    }

    [[nodiscard]] std::shared_ptr<JsCallRegistry> registry() const {
        std::scoped_lock lock{mutex};
        return owned;
    }

private:
    mutable std::mutex              mutex;
    std::shared_ptr<JsCallRegistry> owned;  // set once, never replaced: `active` stays valid as long as this source
    std::atomic<JsCallRegistry*>    active{nullptr};
};

// --- Browsers --------------------------------------------------------------------------------------------------

/// A connected browser, as the application knows it at one moment.
struct BrowserInfo {
    std::uint64_t id           = 0;
    bool          embeddedView = false;  // it proved that it is the view of an embedded frontend
    bool          localClient  = false;  // UI::isLocalClient
    bool          started      = false;  // its onUIStarted handlers have returned
    bool          closed       = false;  // its connection closed, and is about to be released
    bool          caller       = false;  // it is the page that asks
    std::string   path;                  // UI::path
    std::string   space;                 // the path of its space, empty outside the spaces
    std::size_t   pendingWrites  = 0;    // frames queued for it and not yet written to the network
    std::size_t   pendingResults = 0;    // typed calls of C++ whose result it has not returned
    std::size_t   pendingCalls   = 0;    // its calls that a C++ callback has not answered yet
};

/// The bits of a browser's flags, in a row of webfront.inspector.browsers.
namespace browser_flag {
inline constexpr unsigned embeddedView = 1;
inline constexpr unsigned localClient  = 2;
inline constexpr unsigned started      = 4;
inline constexpr unsigned closed       = 8;
inline constexpr unsigned caller       = 16;
}  // namespace browser_flag

/// A browser as webfront.inspector.browsers describes it: (identifier, flags, path, space, pending writes, pending
/// results of typed C++ calls, pending answers of C++ callbacks).
using BrowserRow = std::tuple<double, double, std::string, std::string, double, double, double>;
/// A page of browsers: (rows, next, tasks of the server's scope). `next` is the first identifier of the following page.
using BrowserPage = std::tuple<std::vector<BrowserRow>, double, double>;

inline constexpr std::size_t maxBrowserRowBytes = detail::encodedTuple + 5 * detail::encodedNumber + 2 * detail::encodedText(maxTextBytes);
static_assert(maxBrowserRowBytes + responseHeaderBytes <= minPageBytes);

/**
 * The page that webfront.inspector.browsers(from, count) answers, from the browsers in the order of their identifiers:
 * those whose identifier is at least `from` (a connection's identifier may be 0, so the cursor is the first one to serve),
 * at most `count` and as many as fit `budget`. `next` is 0 at the end.
 */
[[nodiscard]] inline BrowserPage browserPage(const std::vector<BrowserInfo>& browsers, double from, double count, std::size_t tasks, std::size_t budget) {
    const auto              first  = detail::pageNumber(from, "cursor");
    const auto              wanted = std::min<std::uint64_t>(detail::pageNumber(count, "count"), maxPageCount);
    const auto              room   = detail::rowsRoom(budget);
    std::vector<BrowserRow> rows;
    std::size_t             used = 0;
    double                  next = 0;
    for (const auto& browser : browsers) {
        if (browser.id < first)
            continue;
        const auto path  = boundedText(browser.path);
        const auto space = boundedText(browser.space);
        const auto bytes = detail::encodedTuple + 5 * detail::encodedNumber + detail::encodedText(path.size()) + detail::encodedText(space.size());
        if (rows.size() == wanted || used + bytes > room) {
            next = static_cast<double>(browser.id);
            break;
        }
        used                += bytes;
        const unsigned flags = (browser.embeddedView ? browser_flag::embeddedView : 0u) | (browser.localClient ? browser_flag::localClient : 0u)
                               | (browser.started ? browser_flag::started : 0u) | (browser.closed ? browser_flag::closed : 0u)
                               | (browser.caller ? browser_flag::caller : 0u);
        rows.emplace_back(static_cast<double>(browser.id),
                          static_cast<double>(flags),
                          path,
                          space,
                          static_cast<double>(browser.pendingWrites),
                          static_cast<double>(browser.pendingResults),
                          static_cast<double>(browser.pendingCalls));
    }
    return {std::move(rows), next, static_cast<double>(tasks)};
}

}  // namespace webfront::inspect
