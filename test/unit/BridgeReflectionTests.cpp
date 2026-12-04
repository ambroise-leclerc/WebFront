// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-04
//
// WebFront — tests/unit
// Role: Named structures described by C++26 reflection: the same bytes as a description written by hand.
// Thread: bridge-io | Alloc: unrestricted
// LLM: compiled only with -std=c++26 -freflection (GCC 16); the core stays C++23

// Reflected structures (#756): `struct Struct<T> : Reflected<T> { }` describes the public members of T in their order.

#include <webfront/http/WebSocket.hpp>
#include <webfront/Introspection.hpp>
#include <webfront/networking/NetworkingMock.hpp>
#include <webfront/testing/Bdd.hpp>
#include <webfront/weblink/Messages.hpp>

#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

using namespace webfront::bdd;

using namespace std;
using namespace webfront;

namespace reflected_fixture {
struct Pixel {
    int  x{};
    int  y{};
    bool operator==(const Pixel&) const = default;
};
struct Shot {
    [[= bridge::Range{1, 64}]] int samples{4};
    string                         label;
    vector<Pixel>                  corners;
    bool                           operator==(const Shot&) const = default;

private:
    int hidden{};
};
}  // namespace reflected_fixture

template <>
struct webfront::bridge::Struct<reflected_fixture::Pixel> : Reflected<reflected_fixture::Pixel> { };
template <>
struct webfront::bridge::Struct<reflected_fixture::Shot> : Reflected<reflected_fixture::Shot> { };

namespace {
using reflected_fixture::Pixel;
using reflected_fixture::Shot;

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
    return value;
}

static_assert(bridge::described<Shot> && bridge::reflected<Shot> && !bridge::listed<Shot>);
static_assert(bridge::fieldCount<Shot>() == 3, "the private member is not a field");
static_assert(bridge::structName<Pixel>() == "Pixel");
}  // namespace

const Scenario reflectedStructures{"A structure described by reflection crosses the bridge as one described by hand", [] {
                                       Shot shot;
                                       shot.samples = 8;
                                       shot.label   = "wide";
                                       shot.corners = {
                                           {  0,   0},
                                           {639, 479}
                                       };
                                       then("its bytes are those of the tuple of its public members, in declaration order", [&] {
                                           require(wireOf(shot)
                                                   == wireOf(tuple<int, string, vector<tuple<int, int>>>{
                                                       8,
                                                       "wide",
                                                       {{0, 0}, {639, 479}}
                                           }));
                                           require(readAs<Shot>(wireOf(shot)) == shot);
                                       });
                                       then("a Range annotation bounds what the page may send", [&] {
                                           auto outside     = shot;
                                           outside.samples  = 65;
                                           const auto bytes = wireOf(outside);
                                           requireThrows<runtime_error>([&] {
                                               (readAs<Shot>(bytes));
                                           });
                                       });
                                       then("its declaration names its members and its bounds", [&] {
                                           requireEqual(inspect::typescriptDeclaration<Shot>(),
                                                        string{"export type Pixel = [x: number, y: number];\n/** samples: 1 to 64 */\nexport type Shot = "
                                                               "[samples: number, label: string, corners: Pixel[]];\n"});
                                       });
                                   }};
