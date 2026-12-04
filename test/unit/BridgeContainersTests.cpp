// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-04
//
// WebFront — tests/unit
// Role: The containers of the standard library on the bridge: encoding, decoding, nesting and bounds.
// Thread: bridge-io | Alloc: unrestricted
// LLM: pins ADR-003 for containers; a new container needs a round trip here and in the browser suite

// Standard containers on the bridge (#757): each family in both directions, nested, and the refusals of the decoder.

#include <webfront/http/WebSocket.hpp>
#include <webfront/networking/NetworkingMock.hpp>
#include <webfront/testing/Bdd.hpp>
#include <webfront/weblink/Messages.hpp>

#include <array>
#include <bitset>
#include <cstdint>
#include <deque>
#include <expected>
#include <forward_list>
#include <initializer_list>
#include <list>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <span>
#include <stack>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#include <version>

#if defined(__cpp_lib_flat_map)
    #include <flat_map>
#endif
#if defined(__cpp_lib_flat_set)
    #include <flat_set>
#endif
#if defined(__cpp_lib_mdspan)
    #include <mdspan>
#endif

using namespace webfront::bdd;

using namespace std;
using namespace webfront;

namespace {

using Code = msg::CodedType;

/// The bytes of `value` alone as the parameter of a function return, without the message header.
template <typename T>
vector<byte> wire(const T& value) {
    msg::FunctionReturn<>                        message;
    websocket::Frame<networking::NetworkingMock> frame{span(reinterpret_cast<const byte*>(message.header().data()), message.header().size())};
    message.encodeParameter(value, frame);
    vector<byte> bytes;
    for (const auto& buffer : frame.toBuffers()) {
        const auto* first = static_cast<const byte*>(buffer.data());
        bytes.insert(bytes.end(), first, first + buffer.size());
    }
    // The WebSocket header and the 8 bytes of the message header precede the payload.
    const auto payload = message.getPayloadSize();
    return vector<byte>(bytes.end() - static_cast<ptrdiff_t>(payload), bytes.end());
}

template <typename T>
T read(const vector<byte>& bytes) {
    T                value{};
    span<const byte> payload{bytes};
    msg::FunctionCall<>::decodeParameter(value, payload);
    if (!payload.empty())
        throw runtime_error("Trailing data after the decoded value");
    return value;
}

template <typename T>
T roundTrip(const T& value) {
    return read<T>(wire(value));
}

Code codeOf(const vector<byte>& bytes) {
    return static_cast<Code>(bytes.at(0));
}

vector<byte> listOf(uint32_t count, initializer_list<vector<byte>> elements) {
    vector<byte> bytes{byte{static_cast<uint8_t>(Code::list)}};
    for (int i = 0; i < 4; ++i)
        bytes.push_back(byte{static_cast<uint8_t>(count >> (8 * i))});
    for (const auto& element : elements)
        bytes.insert(bytes.end(), element.begin(), element.end());
    return bytes;
}

vector<byte> tupleOf(initializer_list<vector<byte>> fields) {
    vector<byte> bytes{byte{static_cast<uint8_t>(Code::tuple)}, byte{static_cast<uint8_t>(fields.size())}};
    for (const auto& field : fields)
        bytes.insert(bytes.end(), field.begin(), field.end());
    return bytes;
}

const vector<byte> undefinedByte{byte{static_cast<uint8_t>(Code::undefined)}};

// What the type traits decide is part of the contract.
static_assert(msg::is_list_v<vector<string>> && msg::is_list_v<deque<string>> && msg::is_list_v<list<string>> && msg::is_list_v<forward_list<string>>);
static_assert(msg::is_list_v<set<string>> && msg::is_list_v<map<string, int>> && msg::is_list_v<unordered_map<string, int>>);
static_assert(msg::is_list_v<vector<optional<double>>>, "numbers that may be absent cannot be a typed array");
static_assert(!msg::is_list_v<deque<int>> && !msg::is_list_v<set<double>> && !msg::is_list_v<list<uint8_t>>, "numbers are a typed array");
static_assert(!msg::is_list_v<string> && !msg::is_list_v<bitset<8>> && !msg::is_list_v<int>);
static_assert(msg::decodable_container<vector<string>> && msg::decodable_container<forward_list<int>> && msg::decodable_container<multimap<int, string>>);
static_assert(msg::decodable_container<array<string, 3>> && !msg::decodable_container<span<const string>>, "a span owns nothing to decode into");
static_assert(msg::container_adaptor<stack<int>> && msg::container_adaptor<queue<string>> && msg::priority_adaptor<priority_queue<int>>);
static_assert(!msg::container_adaptor<vector<int>> && !msg::priority_adaptor<stack<int>>);
static_assert(msg::wire_depth_v<map<string, vector<optional<double>>>> == 3);
static_assert(msg::numericArrayCode<long long>() == Code::array64 && msg::numericArrayCode<unsigned long long>() == Code::arrayU64);
static_assert(msg::numericArrayCode<short>() == Code::array16 && msg::numericArrayCode<signed char>() == Code::array8);

}  // namespace

const Scenario sequenceContainers{"Sequence containers cross the bridge as lists, or as typed arrays when they hold numbers", [] {
                                      given("the sequence containers of strings", [&] {
                                          const vector<string>       names{"alpha", "", "gamma"};
                                          const deque<string>        asDeque(names.begin(), names.end());
                                          const list<string>         asList(names.begin(), names.end());
                                          const forward_list<string> asForward(names.begin(), names.end());
                                          const array<string, 3>     asArray{"alpha", "", "gamma"};
                                          then("each has the bytes of the vector and comes back equal", [&] {
                                              const auto expected = wire(names);
                                              requireEqual(codeOf(expected), Code::list);
                                              require(wire(asDeque) == expected);
                                              require(wire(asList) == expected);
                                              require(wire(asForward) == expected);
                                              require(wire(asArray) == expected);
                                              require(wire(span<const string>(names)) == expected);
                                              require(roundTrip(asDeque) == asDeque);
                                              require(roundTrip(asList) == asList);
                                              require(roundTrip(asForward) == asForward);
                                              require(roundTrip(asArray) == asArray);
                                          });
                                          then("an empty container is an empty list", [&] {
                                              require(roundTrip(deque<string>{}).empty());
                                              require(roundTrip(forward_list<string>{}).empty());
                                              require(wire(list<string>{}) == listOf(0, {}));
                                          });
                                          then("a fixed-size array refuses another number of elements", [&] {
                                              requireThrows<runtime_error>([&] {
                                                  (read<array<string, 2>>(wire(names)));
                                              });
                                          });
                                      });
                                      given("containers of numbers that are not contiguous", [&] {
                                          const deque<int32_t>        numbers{3, -1, 2};
                                          const list<double>          reals{0.5, -2.25};
                                          const forward_list<uint8_t> bytes{1, 2, 255};
                                          then("they are the typed array a vector would be", [&] {
                                              require(wire(numbers) == wire(vector<int32_t>{3, -1, 2}));
                                              require(wire(reals) == wire(vector<double>{0.5, -2.25}));
                                              require(wire(bytes) == wire(vector<uint8_t>{1, 2, 255}));
                                              requireEqual(codeOf(wire(numbers)), Code::array32);
                                          });
                                          then("they come back equal", [&] {
                                              require(roundTrip(numbers) == numbers);
                                              require(roundTrip(reals) == reals);
                                              require(roundTrip(bytes) == bytes);
                                          });
                                          then("an integer type travels by its size and signedness", [&] {
                                              const vector<long long>     wide{-5, 1LL << 40};
                                              const vector<unsigned long> natural{7, 9};
                                              requireEqual(codeOf(wire(wide)), Code::array64);
                                              require(roundTrip(wide) == wide);
                                              require(roundTrip(natural) == natural);
                                          });
                                          then("a list of numbers sent by the page, where a typed array was expected, is accepted", [&] {
                                              const auto fromPage = listOf(3, {wire(3.0), wire(-1.0), wire(2.0)});
                                              require(read<deque<int32_t>>(fromPage) == numbers);
                                              require(read<vector<int32_t>>(fromPage) == vector<int32_t>({3, -1, 2}));
                                              require(read<vector<int32_t>>(tupleOf({wire(3.0), wire(-1.0), wire(2.0)})) == vector<int32_t>({3, -1, 2}));
                                          });
                                          then("a typed array of another element type is refused", [&] {
                                              requireThrows<runtime_error>([&] {
                                                  (read<deque<int32_t>>(wire(vector<double>{1})));
                                              });
                                              requireThrows<runtime_error>([&] {
                                                  (read<deque<string>>(wire(vector<double>{1})));
                                              });
                                          });
                                      });
                                      given("containers of booleans", [&] {
                                          const vector<bool> flags{true, false, true};
                                          const deque<bool>  asDeque{true, false, true};
                                          then("they are lists of booleans", [&] {
                                              require(wire(flags) == listOf(3, {wire(true), wire(false), wire(true)}));
                                              require(roundTrip(flags) == flags);
                                              require(roundTrip(asDeque) == asDeque);
                                          });
                                      });
                                      given("a built-in array of numbers and one of strings", [&] {
                                          const int    numbers[] = {1, 2, 3};
                                          const string names[]   = {"a", "b"};
                                          then("they are encoded as their std::array would be", [&] {
                                              require(wire(numbers) == wire(array<int, 3>{1, 2, 3}));
                                              require(wire(names) == wire(array<string, 2>{"a", "b"}));
                                          });
                                      });
                                  }};

const Scenario associativeContainers{"Associative and unordered containers cross the bridge as lists of keys or of key and value pairs", [] {
                                         given("sets of strings and of numbers", [&] {
                                             const set<string>           ordered{"b", "a", "c"};
                                             const multiset<string>      repeated{"a", "a", "b"};
                                             const unordered_set<string> hashed{"x", "y"};
                                             const set<int>              numbers{3, 1, 2};
                                             then("a set is the list of its keys in its order, and a set of numbers a typed array", [&] {
                                                 require(wire(ordered) == wire(vector<string>{"a", "b", "c"}));
                                                 require(wire(numbers) == wire(vector<int>{1, 2, 3}));
                                             });
                                             then("they come back equal", [&] {
                                                 require(roundTrip(ordered) == ordered);
                                                 require(roundTrip(repeated) == repeated);
                                                 require(roundTrip(hashed) == hashed);
                                                 require(roundTrip(numbers) == numbers);
                                                 require(roundTrip(unordered_multiset<int>{4, 4, 5}) == unordered_multiset<int>({4, 4, 5}));
                                             });
                                             then("a key given twice is refused by a set and kept by a multiset", [&] {
                                                 const auto twice = wire(vector<string>{"a", "a"});
                                                 requireThrows<runtime_error>([&] {
                                                     (read<set<string>>(twice));
                                                 });
                                                 requireThrows<runtime_error>([&] {
                                                     (read<unordered_set<string>>(twice));
                                                 });
                                                 requireThrows<runtime_error>([&] {
                                                     (read<set<int>>(wire(vector<int>{1, 1})));
                                                 });
                                                 requireEqual(read<multiset<string>>(twice).size(), size_t{2});
                                             });
                                         });
                                         given("maps", [&] {
                                             const map<string, double> scores{
                                                 {"ada", 1.5},
                                                 {"bob",  -2}
                                             };
                                             const multimap<int, string> many{
                                                 {1, "a"},
                                                 {1, "b"},
                                                 {2, "c"}
                                             };
                                             const unordered_map<string, bool> flags{
                                                 { "on",  true},
                                                 {"off", false}
                                             };
                                             then("a map is the list of its pairs, each a tuple of two", [&] {
                                                 require(wire(scores)
                                                         == wire(vector<tuple<string, double>>{
                                                             {"ada", 1.5},
                                                             {"bob",  -2}
                                                 }));
                                             });
                                             then("they come back equal", [&] {
                                                 require(roundTrip(scores) == scores);
                                                 require(roundTrip(many) == many);
                                                 require(roundTrip(flags) == flags);
                                                 require(roundTrip(unordered_multimap<int, int>{
                                                             {1, 2},
                                                             {1, 3}
                                                 })
                                                         == unordered_multimap<int, int>({{1, 2}, {1, 3}}));
                                                 require(roundTrip(map<string, double>{}).empty());
                                             });
                                             then("a key given twice is refused by a map and kept by a multimap", [&] {
                                                 const auto twice = wire(vector<pair<int, string>>{
                                                     {1, "a"},
                                                     {1, "b"}
                                                 });
                                                 requireThrows<runtime_error>([&] {
                                                     (read<map<int, string>>(twice));
                                                 });
                                                 requireThrows<runtime_error>([&] {
                                                     (read<unordered_map<int, string>>(twice));
                                                 });
                                                 requireEqual(read<multimap<int, string>>(twice).size(), size_t{2});
                                             });
                                             then("an entry that is not a pair is refused", [&] {
                                                 requireThrows<runtime_error>([&] {
                                                     (read<map<string, double>>(wire(vector<string>{"ada"})));
                                                 });
                                                 requireThrows<runtime_error>([&] {
                                                     (read<map<string, double>>(wire(vector<tuple<string, double, bool>>{
                                                         {"ada", 1, true}
                                                     })));
                                                 });
                                             });
                                         });
#if defined(__cpp_lib_flat_map) && defined(__cpp_lib_flat_set)
                                         given("the flat containers", [&] {
                                             const flat_map<string, int> counts{
                                                 {"a", 1},
                                                 {"b", 2}
                                             };
                                             const flat_set<string> names{"b", "a"};
                                             then("they travel as the ordered containers do", [&] {
                                                 require(wire(counts)
                                                         == wire(map<string, int>{
                                                             {"a", 1},
                                                             {"b", 2}
                                                 }));
                                                 require(wire(names) == wire(set<string>{"a", "b"}));
                                                 require(roundTrip(counts) == counts);
                                                 require(roundTrip(names) == names);
                                             });
                                         });
#endif
                                     }};

const Scenario optionalsVariants{"Optionals, variants and expected values cross the bridge", [] {
                                     given("optionals", [&] {
                                         then("an empty optional is the undefined code and a value is the value itself", [&] {
                                             require(wire(optional<double>{}) == undefinedByte);
                                             require(wire(optional<double>{2.5}) == wire(2.5));
                                             require(wire(optional<string>{"x"}) == wire(string{"x"}));
                                         });
                                         then("they come back equal, nested included", [&] {
                                             require(roundTrip(optional<double>{}) == nullopt);
                                             require(roundTrip(optional<double>{2.5}) == 2.5);
                                             require(roundTrip(optional<vector<string>>{
                                                         {"a", "b"}
                                             })
                                                     == vector<string>({"a", "b"}));
                                             require(roundTrip(tuple<int, optional<string>, bool>{1, nullopt, true})
                                                     == tuple<int, optional<string>, bool>{1, nullopt, true});
                                         });
                                         then("a value that is not optional refuses the undefined code", [&] {
                                             requireThrows<runtime_error>([&] {
                                                 (read<double>(undefinedByte));
                                             });
                                             requireThrows<runtime_error>([&] {
                                                 (read<string>(undefinedByte));
                                             });
                                             requireThrows<runtime_error>([&] {
                                                 (read<vector<string>>(undefinedByte));
                                             });
                                         });
                                     });
                                     given("a list whose elements may be absent", [&] {
                                         const vector<optional<double>> samples{1.5, nullopt, -3};
                                         then("it is a list of numbers and undefined values, and comes back equal", [&] {
                                             require(wire(samples) == listOf(3, {wire(1.5), undefinedByte, wire(-3.0)}));
                                             require(roundTrip(samples) == samples);
                                             require(roundTrip(vector<optional<double>>{nullopt, nullopt}) == vector<optional<double>>({nullopt, nullopt}));
                                         });
                                         then("the values present must still be of one type", [&] {
                                             requireThrows<runtime_error>([&] {
                                                 (read<vector<optional<bool>>>(listOf(3, {wire(true), undefinedByte, wire(1.0)})));
                                             });
                                         });
                                     });
                                     given("variants", [&] {
                                         using Value = variant<monostate, double, string, vector<string>>;
                                         then("a variant is the index of its alternative and its value", [&] {
                                             require(wire(Value{string{"x"}}) == tupleOf({wire(2.0), wire(string{"x"})}));
                                             require(wire(Value{}) == tupleOf({wire(0.0), undefinedByte}));
                                         });
                                         then("each alternative comes back", [&] {
                                             require(roundTrip(Value{}) == Value{});
                                             require(roundTrip(Value{4.5}) == Value{4.5});
                                             require(roundTrip(Value{string{"x"}}) == Value{string{"x"}});
                                             require(roundTrip(Value{vector<string>{"a"}}) == Value{vector<string>{"a"}});
                                         });
                                         then("an index out of range, a value of another alternative and a bare value are refused", [&] {
                                             requireThrows<runtime_error>([&] {
                                                 (read<Value>(tupleOf({wire(4.0), wire(1.0)})));
                                             });
                                             requireThrows<runtime_error>([&] {
                                                 (read<Value>(tupleOf({wire(-1.0), wire(1.0)})));
                                             });
                                             // A fraction is not truncated into the alternative before it.
                                             requireThrows<runtime_error>([&] {
                                                 (read<Value>(tupleOf({wire(1.9), wire(1.0)})));
                                             });
                                             requireThrows<runtime_error>([&] {
                                                 (read<Value>(tupleOf({wire(true), wire(1.0)})));
                                             });
                                             requireThrows<runtime_error>([&] {
                                                 (read<Value>(tupleOf({wire(2.0), wire(1.0)})));
                                             });
                                             requireThrows<runtime_error>([&] {
                                                 (read<Value>(wire(1.0)));
                                             });
                                         });
                                         then("a list of variants holding different alternatives is not a list of one wire shape", [&] {
                                             // Documented: the alternatives of the elements of a list must have one shape on the wire.
                                             require(roundTrip(vector<variant<int, double>>{1, 2.5}) == vector<variant<int, double>>({1, 2.5}));
                                             requireThrows<runtime_error>([&] {
                                                 (roundTrip(vector<variant<int, string>>{1, string{"x"}}));
                                             });
                                         });
                                     });
                                     given("expected values", [&] {
                                         using Result = expected<vector<int>, string>;
                                         then("a value and an error come back, and the first field tells them apart", [&] {
                                             require(wire(Result{unexpect, "no"}) == tupleOf({wire(false), wire(string{"no"})}));
                                             require(roundTrip(Result{
                                                         vector<int>{1, 2}
                                             })
                                                     == Result{vector<int>{1, 2}});
                                             require(roundTrip(Result{unexpect, "no"}) == Result{unexpect, "no"});
                                         });
                                         then("an expected<void, E> carries no value", [&] {
                                             require(wire(expected<void, string>{}) == tupleOf({wire(true), undefinedByte}));
                                             require(roundTrip(expected<void, string>{}).has_value());
                                             requireEqual(roundTrip(expected<void, string>{unexpect, "no"}).error(), string{"no"});
                                         });
                                         then("a first field that is not a boolean is refused", [&] {
                                             requireThrows<runtime_error>([&] {
                                                 static_cast<void>(read<Result>(tupleOf({wire(1.0), wire(vector<int>{1})})));
                                             });
                                         });
                                     });
                                     given("pairs", [&] {
                                         then("a pair is a tuple of two", [&] {
                                             require(wire(pair<string, int>{"a", 1}) == wire(tuple<string, int>{"a", 1}));
                                             require(roundTrip(pair<string, int>{"a", 1}) == pair<string, int>{"a", 1});
                                         });
                                     });
                                 }};

const Scenario adaptorsMdspan{"Container adaptors and multidimensional views cross the bridge", [] {
                                  given("a stack and a queue", [&] {
                                      stack<string> pile;
                                      queue<int>    line;
                                      for (const auto* text : {"bottom", "middle", "top"})
                                          pile.emplace(text);
                                      for (const int value : {1, 2, 3})
                                          line.push(value);
                                      then("they are their container, first pushed first", [&] {
                                          require(wire(pile) == wire(vector<string>{"bottom", "middle", "top"}));
                                          require(wire(line) == wire(vector<int>{1, 2, 3}));
                                      });
                                      then("they come back equal", [&] {
                                          require(roundTrip(pile) == pile);
                                          require(roundTrip(line) == line);
                                      });
                                  });
                                  given("a priority queue", [&] {
                                      priority_queue<int>    heap;
                                      priority_queue<string> words;
                                      for (const int value : {2, 9, 4, 9})
                                          heap.push(value);
                                      for (const auto* text : {"pear", "apple", "zebra"})
                                          words.emplace(text);
                                      then("it is encoded in the order it would be popped", [&] {
                                          require(wire(heap) == wire(vector<int>{9, 9, 4, 2}));
                                          require(wire(words) == wire(vector<string>{"zebra", "pear", "apple"}));
                                      });
                                      then("it comes back with the same elements", [&] {
                                          auto back = roundTrip(heap);
                                          requireEqual(back.size(), size_t{4});
                                          requireEqual(back.top(), 9);
                                          back.pop();
                                          back.pop();
                                          requireEqual(back.top(), 4);
                                      });
                                  });
#if defined(__cpp_lib_mdspan)
                                  given("a std::mdspan over six numbers in two rows", [&] {
                                      const array<float, 6>                          values{1, 2, 3, 4, 5, 6};
                                      const mdspan<const float, dextents<size_t, 2>> grid{values.data(), 2, 3};
                                      then("it is the tuple of its elements and of its extents", [&] {
                                          require(wire(grid) == tupleOf({wire(values), wire(vector<uint32_t>{2, 3})}));
                                      });
                                  });
#endif
                              }};

const Scenario nestedContainers{
    "Containers nest, and the decoder bounds what a message makes it do",
    [] {
        given("containers inside containers", [&] {
            const map<string, vector<optional<double>>> series{
                {"a", {1.0, nullopt}},
                {"b",             {}},
                {"c",      {nullopt}}
            };
            const vector<vector<string>> table{
                {"a", "b"},
                {},
                {"c"}
            };
            const vector<map<string, set<int>>> deep{
                {{"x", {1, 2}}},
                {},
                {{"y", {}}, {"z", {3}}}
            };
            then("they come back equal", [&] {
                require(roundTrip(series) == series);
                require(roundTrip(table) == table);
                require(roundTrip(deep) == deep);
                require(roundTrip(vector<list<deque<bool>>>{
                            {{true}, {}},
                            {}
                })
                        == vector<list<deque<bool>>>({{{true}, {}}, {}}));
            });
            then("an empty inner list agrees with any other, and inner lists must still agree with each other", [&] {
                require(read<vector<vector<string>>>(listOf(3, {listOf(0, {}), wire(vector<string>{"a"}), listOf(0, {})})).size() == 3);
                requireThrows<runtime_error>([&] {
                    (read<vector<vector<tuple<bool>>>>(listOf(2, {listOf(1, {wire(tuple<bool>{true})}), listOf(1, {wire(tuple<double>{1})})})));
                });
                requireThrows<runtime_error>([&] {
                    (read<vector<vector<tuple<bool>>>>(listOf(3, {listOf(0, {}), listOf(1, {wire(tuple<bool>{true})}), listOf(1, {wire(tuple<double>{1})})})));
                });
            });
        });
        given("a message that announces more than it holds", [&] {
            then("an inner list whose count exceeds the message is refused before anything is allocated for it", [&] {
                auto inner = listOf(0xffffffffu, {wire(string{"a"})});
                requireThrows<runtime_error>([&] {
                    (read<vector<vector<string>>>(listOf(1, {inner})));
                });
                requireThrows<runtime_error>([&] {
                    (read<map<string, vector<string>>>(listOf(1, {tupleOf({wire(string{"k"}), inner})})));
                });
            });
            then("lists nested deeper than the shared limit are refused by the shape check", [&] {
                // 40 list headers of one element each, then a string: deeper than any destination type needs to be.
                vector<byte> bytes;
                for (int level = 0; level < 40; ++level) {
                    const auto header = listOf(1, {});
                    bytes.insert(bytes.end(), header.begin(), header.end());
                }
                const auto leaf = wire(string{"x"});
                bytes.insert(bytes.end(), leaf.begin(), leaf.end());
                requireThrows<runtime_error>([&] {
                    (read<vector<vector<vector<string>>>>(bytes));
                });
            });
        });
        given("a message reused for another call", [&] {
            msg::FunctionReturn<>                        message;
            websocket::Frame<networking::NetworkingMock> frame{span(reinterpret_cast<const byte*>(message.header().data()), message.header().size())};
            message.encodeParameter(deque<int>{1, 2, 3}, frame);
            then("reset releases the copies made for the containers", [&] {
                requireEqual(message.getParametersCount(), uint8_t{1});
                message.reset();
                requireEqual(message.getPayloadSize(), size_t{0});
                requireEqual(message.getParametersCount(), uint8_t{0});
            });
        });
    }};
