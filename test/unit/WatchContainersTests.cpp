// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-04
//
// WebFront — tests/unit
// Role: A watch on each container of the standard library: none is opaque, each shows its elements (ADR-027, section 4).
// Thread: worker-safe | Alloc: unrestricted
// LLM: a container the inspectors learn to read needs a watch here

// Watches on standard containers (#757): the structures that cross the bridge are the ones the inspectors read.

#include "WatchHarness.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <expected>
#include <filesystem>
#include <forward_list>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <span>
#include <stack>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <version>

#if defined(__cpp_lib_flat_map)
    #include <flat_map>
#endif
#if defined(__cpp_lib_mdspan)
    #include <mdspan>
#endif

using namespace webfront::bdd;
using namespace watch_fixture;
namespace inspect = webfront::inspect;

namespace {

/// The values of the children of the root of a watch on `object`, the root's own first.
template <typename T>
std::vector<std::string> rootValues(Bench& bench, std::string name, T& object) {
    return valuesOf(bench.open(bench.watch(std::move(name), visiting(object))));
}

static_assert(inspect::kindOf<std::forward_list<int>>() == "sequence");
static_assert(inspect::kindOf<std::deque<int>>() == "sequence" && inspect::kindOf<std::set<std::string>>() == "sequence");
static_assert(inspect::kindOf<std::unordered_map<int, int>>() == "map" && inspect::kindOf<std::multimap<int, int>>() == "map");
static_assert(inspect::kindOf<std::stack<int>>() == "sequence" && inspect::kindOf<std::priority_queue<int>>() == "sequence");
static_assert(inspect::kindOf<std::unique_ptr<int>>() == "optional" && inspect::kindOf<std::shared_ptr<int>>() == "optional");
static_assert(inspect::kindOf<std::reference_wrapper<int>>() == "optional");
static_assert(inspect::kindOf<std::expected<int, std::string>>() == "variant");
static_assert(inspect::kindOf<std::atomic<int>>() == "integer" && inspect::kindOf<std::atomic<bool>>() == "bool");
static_assert(inspect::kindOf<std::filesystem::path>() == "string", "a path is not the sequence of its components");
static_assert(inspect::kindOf<std::chrono::milliseconds>() == "formatted");

}  // namespace

const Scenario watchSequences{"A watch shows every sequence container of the standard library (#757)", {"inspector"}, [] {
                                  Bench bench;
                                  then("a deque, a list and an array show their elements", [&] {
                                      std::deque<int>        numbers{3, 1, 2};
                                      std::list<std::string> names{"a", "b"};
                                      std::array<double, 2>  pair{0.5, -1};
                                      requireEqual(rootValues(bench, "deque", numbers), std::vector<std::string>{"", "3", "1", "2"});
                                      requireEqual(rootValues(bench, "list", names), std::vector<std::string>{"", "a", "b"});
                                      requireEqual(rootValues(bench, "array", pair), std::vector<std::string>{"", "0.5", "-1"});
                                  });
                                  then("a forward_list, which has no size, is counted and paged by walking it", [&] {
                                      std::forward_list<int> chain;
                                      for (int value = 499; value >= 0; --value)
                                          chain.push_front(value);
                                      const auto id   = bench.watch("chain", visiting(chain));
                                      auto       page = bench.open(id);
                                      requireEqual(kindOf(nodesOf(page).front()), std::string{"sequence"});
                                      requireEqual(countOf(nodesOf(page).front()), std::size_t{500});
                                      requireEqual(nodesOf(page).size(), std::size_t{201});
                                      requireEqual(valueOf(nodesOf(page)[200]), std::string{"199"});
                                      page = bench.children(id, "", revisionOf(page), nextOf(page));
                                      requireEqual(valueOf(nodesOf(page)[1]), std::string{"200"});
                                  });
                                  then("a vector of booleans shows true and false, read-only", [&] {
                                      std::vector<bool> flags{true, false};
                                      const auto        page = bench.open(bench.watch("flags", visiting(flags)));
                                      requireEqual(valuesOf(page), std::vector<std::string>{"", "true", "false"});
                                      checkEqual(kindOf(nodesOf(page)[1]), std::string{"bool"});
                                      checkEqual(flagsOf(nodesOf(page)[1]), 0u);
                                  });
                                  then("a span shows the elements it designates", [&] {
                                      std::vector<int> storage{7, 8};
                                      std::span<int>   view{storage};
                                      requireEqual(rootValues(bench, "span", view), std::vector<std::string>{"", "7", "8"});
                                  });
                              }};

const Scenario watchAssociative{"A watch shows every associative and unordered container (#757)", {"inspector"}, [] {
                                    Bench bench;
                                    then("sets show their keys in their order", [&] {
                                        std::set<std::string>   ordered{"b", "a"};
                                        std::multiset<int>      repeated{2, 1, 2};
                                        std::unordered_set<int> hashed{5};
                                        requireEqual(rootValues(bench, "set", ordered), std::vector<std::string>{"", "a", "b"});
                                        requireEqual(rootValues(bench, "multiset", repeated), std::vector<std::string>{"", "1", "2", "2"});
                                        requireEqual(rootValues(bench, "unordered_set", hashed), std::vector<std::string>{"", "5"});
                                    });
                                    then("maps show their mapped values, labelled by their keys", [&] {
                                        std::unordered_map<std::string, int> hashed{
                                            {"only", 1}
                                        };
                                        const auto page = bench.open(bench.watch("hashed", visiting(hashed)));
                                        requireEqual(kindOf(nodesOf(page).front()), std::string{"map"});
                                        requireEqual(labelOf(nodesOf(page)[1]), std::string{"only"});
                                        requireEqual(valueOf(nodesOf(page)[1]), std::string{"1"});
                                    });
                                    then("a multimap shows each entry of a repeated key, told apart by its position", [&] {
                                        std::multimap<std::string, int> many{
                                            {"k", 1},
                                            {"k", 2},
                                            {"z", 3}
                                        };
                                        const auto page = bench.open(bench.watch("many", visiting(many)));
                                        requireEqual(valuesOf(page), std::vector<std::string>{"", "1", "2", "3"});
                                        requireEqual(labelOf(nodesOf(page)[1]), std::string{"k"});
                                        requireEqual(labelOf(nodesOf(page)[2]), std::string{"k"});
                                        require(pathOf(nodesOf(page)[1]) != pathOf(nodesOf(page)[2]));
                                    });
#if defined(__cpp_lib_flat_map)
                                    then("a flat_map shows its mapped values as a map does", [&] {
                                        std::flat_map<std::string, int> flat{
                                            {"a", 1},
                                            {"b", 2}
                                        };
                                        const auto page = bench.open(bench.watch("flat", visiting(flat)));
                                        requireEqual(kindOf(nodesOf(page).front()), std::string{"map"});
                                        requireEqual(valuesOf(page), std::vector<std::string>{"", "1", "2"});
                                        requireEqual(labelOf(nodesOf(page)[2]), std::string{"b"});
                                    });
#endif
                                    then("a nested structure unfolds down to its leaves", [&] {
                                        std::map<std::string, std::vector<std::optional<double>>> series{
                                            {"a", {1.5, std::nullopt}}
                                        };
                                        const auto id    = bench.watch("series", visiting(series));
                                        auto       page  = bench.open(id);
                                        const auto entry = pathOf(nodesOf(page)[1]);
                                        requireEqual(kindOf(nodesOf(page)[1]), std::string{"sequence"});
                                        page = bench.children(id, entry, revisionOf(page));
                                        requireEqual(nodesOf(page).size(), std::size_t{3});
                                        requireEqual(valueOf(nodesOf(page)[1]), std::string{"engaged"});
                                        requireEqual(valueOf(nodesOf(page)[2]), std::string{"nullopt"});
                                        page = bench.children(id, pathOf(nodesOf(page)[1]), revisionOf(page));
                                        requireEqual(valueOf(nodesOf(page)[1]), std::string{"1.5"});
                                    });
                                }};

const Scenario watchAdaptorsPointers{"A watch shows adaptors, pointers, expected values, atomics, paths and durations (#757)", {"inspector"}, [] {
                                         Bench bench;
                                         then("a stack and a queue show their container, read-only", [&] {
                                             std::stack<int>         pile;
                                             std::queue<std::string> line;
                                             for (const int value : {1, 2, 3})
                                                 pile.push(value);
                                             line.emplace("first");
                                             line.emplace("second");
                                             const auto page = bench.open(bench.watch("pile", visiting(pile)));
                                             requireEqual(valuesOf(page), std::vector<std::string>{"", "1", "2", "3"});
                                             requireEqual(kindOf(nodesOf(page).front()), std::string{"sequence"});
                                             checkEqual(flagsOf(nodesOf(page)[1]), 0u);
                                             requireEqual(rootValues(bench, "line", line), std::vector<std::string>{"", "first", "second"});
                                         });
                                         then("a priority queue shows every element it holds", [&] {
                                             std::priority_queue<int> heap;
                                             for (const int value : {2, 9, 4})
                                                 heap.push(value);
                                             const auto values = rootValues(bench, "heap", heap);
                                             requireEqual(values.size(), std::size_t{4});
                                             requireEqual(values[1], std::string{"9"});  // the top of the heap comes first in its container
                                         });
                                         then("a smart pointer shows what it designates, or that it designates nothing", [&] {
                                             auto                 owned  = std::make_unique<int>(5);
                                             std::shared_ptr<int> shared = std::make_shared<int>(6);
                                             std::unique_ptr<int> none;
                                             auto                 page = bench.open(bench.watch("owned", visiting(owned)));
                                             requireEqual(valuesOf(page), std::vector<std::string>{"engaged", "5"});
                                             requireEqual(kindOf(nodesOf(page).front()), std::string{"optional"});
                                             requireEqual(rootValues(bench, "shared", shared), std::vector<std::string>{"engaged", "6"});
                                             requireEqual(rootValues(bench, "none", none), std::vector<std::string>{"null"});
                                         });
                                         then("a reference_wrapper shows the object it refers to", [&] {
                                             int  target  = 12;
                                             auto wrapper = std::ref(target);
                                             requireEqual(rootValues(bench, "wrapper", wrapper), std::vector<std::string>{"reference", "12"});
                                         });
                                         then("an expected shows its value or its error", [&] {
                                             std::expected<int, std::string>  value{3};
                                             std::expected<int, std::string>  error{std::unexpect, "refused"};
                                             std::expected<void, std::string> done{};
                                             requireEqual(rootValues(bench, "value", value), std::vector<std::string>{"value", "3"});
                                             const auto page = bench.open(bench.watch("error", visiting(error)));
                                             requireEqual(valuesOf(page), std::vector<std::string>{"error", "refused"});
                                             requireEqual(labelOf(nodesOf(page)[1]), std::string{"error"});
                                             requireEqual(rootValues(bench, "done", done), std::vector<std::string>{"value"});
                                         });
                                         then("an atomic shows the value it holds, with the kind of that value", [&] {
                                             std::atomic<int> counter{41};
                                             const auto       id   = bench.watch("counter", visiting(counter));
                                             auto             page = bench.open(id);
                                             requireEqual(valueOf(nodesOf(page).front()), std::string{"41"});
                                             requireEqual(kindOf(nodesOf(page).front()), std::string{"integer"});
                                             counter = 42;
                                             page    = bench.open(id);
                                             requireEqual(valueOf(nodesOf(page).front()), std::string{"42"});
                                         });
                                         then("a path is a string and a duration is formatted", [&] {
                                             std::filesystem::path     file{"data/grid.bin"};
                                             std::chrono::milliseconds delay{250};
                                             requireEqual(rootValues(bench, "file", file),
                                                          std::vector<std::string>{file.generic_string() == "data/grid.bin"
                                                                                       ? std::string{reinterpret_cast<const char*>(file.u8string().c_str())}
                                                                                       : std::string{}});
                                             requireEqual(rootValues(bench, "delay", delay), std::vector<std::string>{"250ms"});
                                         });
#if defined(__cpp_lib_mdspan)
                                         then("a mdspan shows its elements in row-major order, labelled by their indices", [&] {
                                             std::array<int, 6>                              values{1, 2, 3, 4, 5, 6};
                                             std::mdspan<int, std::dextents<std::size_t, 2>> grid{values.data(), 2, 3};
                                             const auto                                      page = bench.open(bench.watch("grid", visiting(grid)));
                                             requireEqual(valuesOf(page), std::vector<std::string>{"", "1", "2", "3", "4", "5", "6"});
                                             requireEqual(labelOf(nodesOf(page)[1]), std::string{"[0, 0]"});
                                             requireEqual(labelOf(nodesOf(page)[6]), std::string{"[1, 2]"});
                                         });
#endif
                                     }};
