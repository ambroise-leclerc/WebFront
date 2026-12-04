// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-04
//
// WebFront — tests/unit
// Role: Structures described for the bridge, shared by the unit tests and the browser suite's callbacks.
// Thread: worker-safe | Alloc: unrestricted
// LLM: test fixture of named structures (#756); the order of the fields is what the specs expect

#pragma once

#include <webfront/weblink/Structs.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace bridge_fixture {

struct Point {
    double x{};
    double y{};
    bool   operator==(const Point&) const = default;
};

struct Settings {
    int                                 speed{5};
    std::string                         title;
    bool                                wrap{};
    Point                               origin;
    std::vector<Point>                  path;
    std::map<std::string, std::int32_t> counts;
    std::optional<std::string>          note;
    bool                                operator==(const Settings&) const = default;
};

}  // namespace bridge_fixture

template <>
struct webfront::bridge::Struct<bridge_fixture::Point> {
    static constexpr std::string_view name   = "Point";
    static constexpr auto             fields = std::tuple{field("x", &bridge_fixture::Point::x), field("y", &bridge_fixture::Point::y)};
};

template <>
struct webfront::bridge::Struct<bridge_fixture::Settings> {
    static constexpr std::string_view name   = "Settings";
    static constexpr auto             fields = std::tuple{field("speed", &bridge_fixture::Settings::speed, 1, 10),
                                                          field("title", &bridge_fixture::Settings::title),
                                                          field("wrap", &bridge_fixture::Settings::wrap),
                                                          field("origin", &bridge_fixture::Settings::origin),
                                                          field("path", &bridge_fixture::Settings::path),
                                                          field("counts", &bridge_fixture::Settings::counts),
                                                          field("note", &bridge_fixture::Settings::note)};
};
