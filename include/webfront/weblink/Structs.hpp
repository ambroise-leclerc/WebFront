// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-04
//
// WebFront — weblink
// Role: Named structures on the bridge: the description of the members of a C++ type, which crosses as the tuple of its fields.
// Thread: worker-safe | Alloc: zero-hot-path
// LLM: a structure adds no wire code (ADR-003); keep the order of the fields, it is the contract with the page

// Named structures (#756): an application describes the members of a type once, with bridge::Struct<T>, and the type
// then crosses the bridge as the tuple of its fields, in the order of the description. The page receives an array, which
// the generated TypeScript declaration types as a labelled tuple. With C++26 reflection (GCC 16, -freflection) a
// description is one line: `struct Struct<T> : Reflected<T> { }`.

#pragma once

#include <concepts>
#include <cstddef>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#if defined(__cpp_impl_reflection) && defined(__cpp_expansion_statements)
    #include <meta>
    #include <optional>
#endif

namespace webfront::bridge {

/// One member of T: its name for the page and where it is in the object.
template <typename T, typename M>
struct Member {
    std::string_view name;
    M T::*                pointer;
    static constexpr bool bounded = false;
};

/// A numeric member with inclusive bounds: a value outside them, received from the page, is refused.
template <typename T, typename M>
struct BoundedMember {
    /// The bounds of a floating member keep the precision of a number of the page.
    using Bound = std::conditional_t<std::is_floating_point_v<M>, double, M>;

    std::string_view name;
    M T::*                pointer;
    Bound                 min;
    Bound                 max;
    static constexpr bool bounded = true;
};

/// Describes the member `pointer` of T under `name`.
template <typename T, typename M>
[[nodiscard]] constexpr Member<T, M> field(std::string_view name, M T::* pointer) noexcept {
    return {name, pointer};
}

/// Describes a numeric member that must stay within `min` and `max`, both included.
template <typename T, typename M>
    requires(std::is_arithmetic_v<M> && !std::same_as<M, bool>)
[[nodiscard]] constexpr BoundedMember<T, M>
field(std::string_view name, M T::* pointer, typename BoundedMember<T, M>::Bound min, typename BoundedMember<T, M>::Bound max) noexcept {
    return {name, pointer, min, max};
}

/**
 * @brief The description of a structure, which an application specializes:
 *
 *     template <> struct webfront::bridge::Struct<Settings> {
 *         static constexpr std::string_view name = "Settings";
 *         static constexpr auto fields = std::tuple{field("speed", &Settings::speed, 1, 10), field("title", &Settings::title)};
 *     };
 *
 * A member is any type the bridge carries, another structure or a container included.
 */
template <typename T>
struct Struct;

#if defined(__cpp_impl_reflection) && defined(__cpp_expansion_statements)
/// The inclusive bounds of a numeric member of a reflected structure: `[[=webfront::bridge::Range{1, 10}]] int speed;`.
struct Range {
    double min;
    double max;
};

/// The base of a description produced by static reflection: every public non-static data member, in declaration order.
template <typename T>
struct Reflected {
    static constexpr bool             reflected = true;
    static constexpr std::string_view name      = std::meta::identifier_of(^^T);
};

/// A structure whose description is produced by reflection.
template <typename T>
concept reflected = requires { requires Struct<T>::reflected; };
#else
template <typename T>
concept reflected = false;
#endif

/// A structure described member by member.
template <typename T>
concept listed = requires {
    { Struct<T>::name } -> std::convertible_to<std::string_view>;
    Struct<T>::fields;
    std::tuple_size<std::remove_cvref_t<decltype(Struct<T>::fields)>>::value;
};

/// A type the bridge carries as the tuple of its described fields.
template <typename T>
concept described = listed<std::remove_cvref_t<T>> || reflected<std::remove_cvref_t<T>>;

namespace detail {
template <typename T>
inline constexpr std::size_t listedFieldCount = std::tuple_size_v<std::remove_cvref_t<decltype(Struct<T>::fields)>>;
}  // namespace detail

/// Calls `visit(description of the member)` for each field of the described structure T, in the order of the description.
/// No object of T is needed.
template <typename T, typename Visitor>
    requires described<T>
constexpr void forEachMember(Visitor&& visit) {
    if constexpr (listed<T>)
        std::apply(
            [&](const auto&... member) {
                (visit(member), ...);
            },
            Struct<T>::fields);
#if defined(__cpp_impl_reflection) && defined(__cpp_expansion_statements)
    else {
        template for (constexpr auto member : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()))) {
            if constexpr (std::meta::is_public(member)) {
                static_assert(!std::meta::is_bit_field(member), "A reflected structure cannot have a public bit-field: use a plain member");
                using M               = std::remove_cvref_t<decltype(std::declval<T&>().[:member:])>;
                constexpr auto ranges = std::define_static_array(std::meta::annotations_of_with_type(member, ^^Range));
                static_assert(ranges.size() <= 1, "bridge::Range is repeated on a member");
                if constexpr (ranges.size() == 1) {
                    static_assert(std::is_arithmetic_v<M> && !std::same_as<M, bool>, "bridge::Range applies to numeric members only");
                    constexpr auto range = std::meta::extract<Range>(ranges[0]);
                    using Bound          = typename BoundedMember<T, M>::Bound;
                    static_assert(static_cast<double>(static_cast<Bound>(range.min)) == range.min
                                      && static_cast<double>(static_cast<Bound>(range.max)) == range.max,
                                  "The bounds of an integer member must be integers of its type");
                    visit(BoundedMember<T, M>{std::meta::identifier_of(member), &[:member:], static_cast<Bound>(range.min), static_cast<Bound>(range.max)});
                } else
                    visit(Member<T, M>{std::meta::identifier_of(member), &[:member:]});
            }
        }
    }
#endif
}

/// Calls `visit(description of the member, member)` for each field of `object`, in the order of the description.
template <typename Object, typename Visitor>
    requires described<Object>
constexpr void forEachField(Object& object, Visitor&& visit) {
    forEachMember<std::remove_cv_t<Object>>([&](const auto& member) {
        visit(member, object.*(member.pointer));
    });
}

/// The number of fields of the described structure T.
template <typename T>
    requires described<T>
[[nodiscard]] constexpr std::size_t fieldCount() {
    using U = std::remove_cvref_t<T>;
    if constexpr (listed<U>)
        return detail::listedFieldCount<U>;
#if defined(__cpp_impl_reflection) && defined(__cpp_expansion_statements)
    else {
        std::size_t count = 0;
        template for (constexpr auto member : std::define_static_array(std::meta::nonstatic_data_members_of(^^U, std::meta::access_context::unchecked())))
            count += std::meta::is_public(member) ? std::size_t{1} : std::size_t{0};
        return count;
    }
#else
    else
        return 0;
#endif
}

/// The name of the described structure T, as the page declares it.
template <typename T>
    requires described<T>
[[nodiscard]] constexpr std::string_view structName() {
    return Struct<std::remove_cvref_t<T>>::name;
}

}  // namespace webfront::bridge
