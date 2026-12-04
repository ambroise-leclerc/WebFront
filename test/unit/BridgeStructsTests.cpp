// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-04
//
// WebFront — tests/unit
// Role: Named structures on the bridge: encoding as the tuple of the fields, nesting, bounds, declarations and watches.
// Thread: bridge-io | Alloc: unrestricted
// LLM: pins ADR-003 for described structures; no wire code is added

// Named structures (#756): a described type crosses the bridge as the tuple of its fields.

#include "BridgeStructsFixture.hpp"
#include "WatchHarness.hpp"
#include <webfront/http/WebSocket.hpp>
#include <webfront/Introspection.hpp>
#include <webfront/networking/NetworkingMock.hpp>
#include <webfront/testing/Bdd.hpp>
#include <webfront/weblink/Messages.hpp>

#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

using namespace webfront::bdd;

namespace {
struct Ratio {
    float value{1};
};
struct Fixed {
    explicit Fixed(int given) : value(given) { }
    int value;
};
struct OtherPoint {
    double z{};
};
}  // namespace

template <>
struct webfront::bridge::Struct<Fixed> {
    static constexpr std::string_view name   = "Fixed";
    static constexpr auto             fields = std::tuple{field("value", &Fixed::value)};
};
template <>
struct webfront::bridge::Struct<OtherPoint> {
    static constexpr std::string_view name   = "Point";
    static constexpr auto             fields = std::tuple{field("z", &OtherPoint::z)};
};

template <>
struct webfront::bridge::Struct<Ratio> {
    static constexpr std::string_view name   = "Ratio";
    static constexpr auto             fields = std::tuple{field("value", &Ratio::value, 0.1, 10)};
};

using namespace std;
using namespace webfront;
using bridge_fixture::Point;
using bridge_fixture::Settings;

namespace {

template <typename T>
vector<byte> wireOf(const T& value) {
    msg::FunctionReturn<>                        message;
    websocket::Frame<networking::NetworkingMock> frame{span(reinterpret_cast<const byte*>(message.header().data()), message.header().size())};
    message.encodeParameter(value, frame);
    vector<byte> bytes;
    for (const auto& buffer : frame.toBuffers()) {
        const auto* first = static_cast<const byte*>(buffer.data());
        bytes.insert(bytes.end(), first, first + buffer.size());
    }
    return vector<byte>(bytes.end() - static_cast<ptrdiff_t>(message.getPayloadSize()), bytes.end());
}

template <typename T>
T readAs(const vector<byte>& bytes) {
    T                value{};
    span<const byte> payload{bytes};
    msg::FunctionCall<>::decodeParameter(value, payload);
    if (!payload.empty())
        throw runtime_error("Trailing data after the decoded value");
    return value;
}

using SettingsTuple = tuple<int, string, bool, tuple<double, double>, vector<tuple<double, double>>, map<string, int32_t>, optional<string>>;

static_assert(bridge::described<Settings> && bridge::described<const Point&> && !bridge::described<int> && !bridge::described<string>);
static_assert(bridge::fieldCount<Settings>() == 7 && bridge::structName<Point>() == "Point");
static_assert(msg::wire_depth_v<Point> == 1 && msg::wire_depth_v<Settings> == 3);
static_assert(inspect::kindOf<Point>() == "tuple");

Settings sample() {
    return {
        .speed  = 7,
        .title  = "demo",
        .wrap   = true,
        .origin = {     1.5,       -2},
        .path   = {  {0, 0},   {3, 4}},
        .counts = {{"a", 1}, {"b", 2}},
        .note   = nullopt
    };
}

}  // namespace

const Scenario namedStructures{
    "A described structure crosses the bridge as the tuple of its fields",
    [] {
        given("a structure holding scalars, another structure, a container of structures, a map and an optional", [&] {
            const auto settings = sample();
            then("its bytes are those of the tuple of its fields: no wire code is added", [&] {
                const SettingsTuple same{
                    7,
                    "demo",
                    true,
                    {     1.5,       -2},
                    {  {0, 0},   {3, 4}},
                    {{"a", 1}, {"b", 2}},
                    nullopt
                };
                require(wireOf(settings) == wireOf(same));
                require(wireOf(Point{1, 2}) == wireOf(tuple<double, double>{1, 2}));
            });
            then("it comes back equal, alone and inside containers", [&] {
                require(readAs<Settings>(wireOf(settings)) == settings);
                const vector<Settings> several{settings, Settings{}};
                require(readAs<vector<Settings>>(wireOf(several)) == several);
                const map<string, Point> named{
                    {"a", {1, 2}}
                };
                require((readAs<map<string, Point>>(wireOf(named))) == named);
                require(readAs<optional<Point>>(wireOf(optional<Point>{})) == nullopt);
            });
        });
        given("values received from the page", [&] {
            auto settings = sample();
            then("a bounded field accepts its bounds and refuses a value outside them", [&] {
                settings.speed = 1;
                requireEqual(readAs<Settings>(wireOf(settings)).speed, 1);
                settings.speed = 10;
                requireEqual(readAs<Settings>(wireOf(settings)).speed, 10);
                for (const int outside : {0, 11, -3}) {
                    settings.speed   = outside;
                    const auto bytes = wireOf(settings);
                    requireThrows<runtime_error>([&] {
                        (readAs<Settings>(bytes));
                    });
                }
            });
            then("a fraction beyond the bounds of an integer field is refused, not truncated into them", [&] {
                for (const double outside : {10.9, 0.5}) {
                    const auto bytes = wireOf(
                        tuple<double, string, bool, tuple<double, double>, vector<tuple<double, double>>, map<string, int32_t>, optional<string>>{
                            outside,
                            "",
                            false,
                            {0, 0},
                            {},
                            {},
                            nullopt
                    });
                    requireThrows<runtime_error>([&] {
                        (readAs<Settings>(bytes));
                    });
                }
            });
            then("a float field is checked as sent, and accepts its own bounds", [&] {
                requireEqual(readAs<Ratio>(wireOf(tuple<double>{0.1})).value, 0.1f);
                requireEqual(readAs<Ratio>(wireOf(Ratio{0.1f})).value, 0.1f);
                requireEqual(readAs<Ratio>(wireOf(tuple<double>{10})).value, 10.0f);
                for (const double outside : {10.0000001, 0.0999999}) {
                    const auto bytes = wireOf(tuple<double>{outside});
                    requireThrows<runtime_error>([&] {
                        (readAs<Ratio>(bytes));
                    });
                }
            });
            then("a structure without a default constructor is declared", [&] {
                requireEqual(inspect::typescriptDeclaration<Fixed>(), string{"export type Fixed = [value: number];\n"});
            });
            then("two structures of the same name are refused", [&] {
                requireThrows<logic_error>([&] {
                    static_cast<void>(inspect::typescriptDeclaration<Point, OtherPoint>());
                });
            });
            then("two structures sharing another are declared with it once", [&] {
                requireEqual(inspect::typescriptDeclaration<Point, Point>(), string{"export type Point = [x: number, y: number];\n"});
            });
            then("a tuple of another number of fields, or a field of another type, is refused", [&] {
                requireThrows<runtime_error>([&] {
                    (readAs<Point>(wireOf(tuple<double>{1})));
                });
                requireThrows<runtime_error>([&] {
                    (readAs<Point>(wireOf(tuple<double, double, double>{1, 2, 3})));
                });
                requireThrows<runtime_error>([&] {
                    (readAs<Point>(wireOf(tuple<double, string>{1, "y"})));
                });
                requireThrows<runtime_error>([&] {
                    (readAs<Point>(wireOf(3.0)));
                });
            });
        });
        given("the declarations for the page", [&] {
            then("a structure is named in a signature and declared as a labelled tuple, with its bounds", [&] {
                requireEqual(inspect::typescriptType<Settings>(), string{"Settings"});
                requireEqual(inspect::typescriptType<vector<Point>>(), string{"Point[]"});
                requireEqual(inspect::typescriptDeclaration<Point>(), string{"export type Point = [x: number, y: number];\n"});
                requireEqual(inspect::typescriptDeclaration<Settings>(),
                             string{"export type Point = [x: number, y: number];\n/** speed: 1 to 10 */\nexport type Settings = [speed: number, title: string, "
                                    "wrap: boolean, origin: Point, path: Point[], "
                                    "counts: [string, number][], note: string | null];\n"});
            });
        });
        given("a watch on a described structure", [&] {
            auto                 settings = sample();
            watch_fixture::Bench bench;
            const auto           page = bench.open(bench.watch("settings", watch_fixture::visiting(settings)));
            then("it is a tuple whose members bear the names of the fields", [&] {
                const auto& nodes = watch_fixture::nodesOf(page);
                requireEqual(watch_fixture::kindOf(nodes.front()), string{"tuple"});
                requireEqual(nodes.size(), size_t{8});
                requireEqual(watch_fixture::labelOf(nodes[1]), string{"speed"});
                requireEqual(watch_fixture::valueOf(nodes[1]), string{"7"});
                requireEqual(watch_fixture::labelOf(nodes[4]), string{"origin"});
                requireEqual(watch_fixture::kindOf(nodes[4]), string{"tuple"});
            });
        });
    }};
