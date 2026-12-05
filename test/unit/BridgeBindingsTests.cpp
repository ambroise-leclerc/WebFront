// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-12-04
//
// WebFront — tests/unit
// Role: The TypeScript declarations written from the registry of C++ functions (wf bindings).
// Thread: bridge-io | Alloc: unrestricted
// LLM: the text must depend only on what is registered, never on the order of registration

// Declarations of the registered functions (#755).

#include "BridgeStructsFixture.hpp"
#include <webfront/Introspection.hpp>
#include <webfront/testing/Bdd.hpp>

#include <bitset>
#include <source_location>
#include <stdexcept>
#include <string>
#include <typeindex>
#include <vector>

using namespace webfront::bdd;

using namespace std;
using namespace webfront;
using bridge_fixture::Point;

struct TreeNode {
    int                   value{};
    std::vector<TreeNode> children;
};

template <>
struct webfront::bridge::Struct<TreeNode> {
    static constexpr std::string_view name   = "TreeNode";
    static constexpr auto             fields = std::tuple{field("value", &TreeNode::value), field("children", &TreeNode::children)};
};

namespace {
/// A function as the application registers one, kept while the returned record lives.
template <typename... Structures>
auto add(inspect::FunctionRegistry& registry, string name, string signature, string scope = {}) {
    auto record            = registry.prepare(name, signature, false, false, source_location::current(), scope);
    record->wholeSignature = signature;
    (inspect::detail::declareStructures<Structures>(record->structures), ...);
    registry.publish(record);
    return record;
}
}  // namespace

const Scenario recursiveStructure{"A structure that holds itself is declared once", [] {
                                      then("the walk of its members ends", [&] {
                                          requireEqual(inspect::typescriptDeclaration<TreeNode>(),
                                                       string{"export type TreeNode = [value: number, children: TreeNode[]];\n"});
                                      });
                                  }};

const Scenario registryBindings{
    "The declarations of the page are written from the registry of C++ functions",
    [] {
        inspect::FunctionRegistry first, second;
        const auto                move   = add<Point>(first, "app.move", "(a: Point) => Promise<void>");
        const auto                greet  = add(first, "app.greet", "(a: string) => Promise<string>");
        const auto                own    = add(first, "webfront.developer.read", "() => Promise<void>");
        const auto                greet2 = add(second, "app.greet", "(a: string) => Promise<string>");
        const auto                move2  = add<Point>(second, "app.move", "(a: Point) => Promise<void>");
        then("names are sorted, structures declared, and WebFront's own functions left out", [&] {
            requireEqual(
                first.bindings(),
                string{"// Written by `wf bindings` from the C++ functions the application registers. Do not edit.\n"
                       "\ntype Point = [x: number, y: number];\n"
                       "\ninterface CppFunctions {\n"
                       "    \"app.greet\": WebFrontCall<(a: string) => Promise<string>>;\n"
                       "    \"app.move\": WebFrontCall<(a: Point) => Promise<void>>;\n"
                       "}\n"

                       "\ndeclare const webFrontList: unique symbol;\n"
                       "\ninterface WebFrontList<T> {\n"
                       "    readonly [webFrontList]: T;\n"
                       "}\n"
                       "\ntype WebFrontInput<T> = T extends ArrayBufferView\n"
                       "    ? T | WebFrontList<number> | readonly number[]\n"
                       "    : T extends readonly unknown[]\n"
                       "        ? { [K in keyof T]: WebFrontInput<T[K]> }\n"
                       "            | (number extends T[\"length\"]\n"
                       "                ? WebFrontList<WebFrontInput<T[number]>>\n"
                       "                : never)\n"
                       "        : T;\n"
                       "\ntype WebFrontCall<F> = F extends (...args: infer A) => infer R ? (...args: { [K in keyof A]: WebFrontInput<A[K]> }) => R : never;\n"
                       "\ninterface WebFrontBridge {\n"
                       "    readonly ready: Promise<void>;\n"
                       "    readonly bound: Promise<void>;\n"
                       "    cppFunction<K extends keyof CppFunctions>(name: K, options?: { signal?: AbortSignal; timeout?: number }): CppFunctions[K];\n"
                       "    defaultTimeout: number;\n"
                       "    list<T>(items: readonly T[]): WebFrontList<T>;\n"
                       "}\n"
                       "\ndeclare const webFront: WebFrontBridge;\n"});
        });
        then("a structure that takes the name of a generated type is refused", [&] {
            const auto taken = add(first, "app.taken", "(a: WebFrontCall) => Promise<void>");
            taken->structures.push_back({"WebFrontCall", std::type_index(typeid(int)), "type WebFrontCall = [];\n"});
            requireThrows<logic_error>([&] {
                static_cast<void>(first.bindings());
            });
        });
        then("the functions that answer with a stream are the names cppStream takes", [&] {
            const auto signature = inspect::typescriptWholeSignature({"number"}, "number", true);
            requireEqual(signature, string{"(a: number) => AsyncIterable<number>"});
            const auto count = add(first, "app.count", signature);
            const auto text  = first.bindings();
            require(text.contains("type WebFrontStreams<F>"));
            require(text.contains("cppStream<K extends WebFrontStreams<CppFunctions>>"));
            require(text.contains("cppFunction<K extends WebFrontAnswers<CppFunctions>>"));
        });
        then("a bitset is named apart, and takes its packed bytes alone", [&] {
            requireEqual(inspect::typescriptType<bitset<12>>(), string{"Uint8Array"});
            string name;
            {
                const inspect::BitsetNaming naming;
                name = inspect::typescriptType<bitset<12>>();
            }
            requireEqual(name, string{"WebFrontBitset"});
            const auto flags = add(first, "app.flags", "(a: WebFrontBitset) => Promise<void>");
            const auto text  = first.bindings();
            require(text.find("interface WebFrontBitset extends Uint8Array {") != string::npos);
            require(text.find("? typeof webFrontBitset extends keyof T ? Uint8Array : T | WebFrontList<number>") != string::npos);
        });
        then("the order of registration does not change them", [&] {
            requireEqual(second.bindings(), first.bindings());
        });
        then("the functions of spaces have their own table, one entry per name", [&] {
            const auto one  = add(first, "say \"hi\"", "() => Promise<void>", "/room/a/");
            const auto two  = add(first, "say \"hi\"", "(a: number) => Promise<void>", "/room/b/");
            const auto text = first.bindings();
            require(text.find("interface SpaceFunctions {\n    \"/room/\": {\n        \"say \\\"hi\\\"\": "
                              "WebFrontCall<() => Promise<void>> & WebFrontCall<(a: number) => Promise<void>>;\n    };\n}")
                    != string::npos);
            const auto other = add(first, "move", "() => Promise<void>", "/game/a/");
            require(first.bindings().find("    \"/game/\": {\n        \"move\":") != string::npos);
            require(text.find("type SpacePageFunctions<S extends keyof SpaceFunctions> =") != string::npos);
        });
    }};

const Scenario expectedJsFunctions{"The JavaScript functions expected of the page are declared in JsFunctions", [] {
                                       inspect::FunctionRegistry first, second;
                                       const auto                expected = [](const vector<string>& parameters, string_view result) {
                                           return inspect::typescriptExpectedSignature(parameters, result);
                                       };
                                       requireEqual(expected({"number", "string"}, "void"), string{"(a: number, b: string) => unknown"});
                                       requireEqual(expected({}, "number"), string{"() => WebFrontResult<number>"});

                                       std::vector<inspect::StructureDeclaration> point;
                                       inspect::detail::declareStructures<Point>(point);
                                       first.expect("chart.draw", expected({"Point"}, "void"), point);
                                       first.expect("chart", expected({}, "boolean"));
                                       first.expect("ask", expected({}, "string"));
                                       second.expect("ask", expected({}, "string"));
                                       second.expect("chart", expected({}, "boolean"));
                                       second.expect("chart.draw", expected({"Point"}, "void"), point);

                                       then("they nest at the dots, with their structures and result type", [&] {
                                           const auto text = first.bindings();
                                           require(text.contains("type Point = [x: number, y: number];\n"));
                                           require(text.contains("interface JsFunctions {\n"
                                                                 "    \"ask\": () => WebFrontResult<string>;\n"
                                                                 "    \"chart\": (() => WebFrontResult<boolean>) & {\n"
                                                                 "        \"draw\": (a: Point) => unknown;\n"
                                                                 "    };\n"
                                                                 "}\n"));
                                           require(text.contains("type WebFrontResult<T> = WebFrontInput<T> | Promise<WebFrontInput<T>>;"));
                                       });
                                       then("the order of declaration does not change them", [&] {
                                           requireEqual(second.bindings(), first.bindings());
                                       });
                                       then("without an expectation there is no table", [&] {
                                           require(!inspect::FunctionRegistry{}.bindings().contains("JsFunctions"));
                                       });
                                       then("declaring again is accepted, another signature is not", [&] {
                                           requireNothrow([&] {
                                               first.expect("ask", expected({}, "string"));
                                           });
                                           requireThrows<std::invalid_argument>([&] {
                                               first.expect("ask", expected({}, "number"));
                                           });
                                       });
                                       then("a name the page cannot resolve is refused", [&] {
                                           for (const auto* name : {"", ".a", "a.", "a..b", "webfront.x", "wfBind.exchange"})
                                               requireThrows<std::invalid_argument>([&] {
                                                   first.expect(name, expected({}, "void"));
                                               });
                                       });
                                   }};
