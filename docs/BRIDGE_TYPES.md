# Types that cross the bridge

A `cppFunction` callback takes and returns these types, and so do `jsFunction<R>`, `jsFunctionSender<R>`, `broadcast`
and the stores. The wire format is binary and typed ([ADR-003](adr/ADR-003-protocole-binaire-et-bornes.md)); nothing is
converted to JSON. A type outside this page does not compile as an argument or a result of the C++ encoder: the error
names it.

## Table

| C++ | On the wire | JavaScript / TypeScript |
| --- | --- | --- |
| `bool` | boolean | `boolean` |
| integers, `float`, `double` | number (IEEE 754 double) | `number` |
| `std::string`, `std::string_view`, `const char*` | string (UTF-8) | `string` |
| `std::tuple<A, B...>`, `std::pair<A, B>` | tuple | `[A, B]` |
| `std::bitset<N>` | packed bytes | `Uint8Array` of `ceil(N / 8)` bytes |
| a container of **numbers**: `std::vector`, `std::array`, `std::span`, a built-in array, `std::deque`, `std::list`, `std::forward_list`, `std::set`, `std::multiset`, `std::unordered_set`, `std::flat_set`, `std::inplace_vector` | typed array | the typed array of the element: `Int32Array`, `Float64Array`, `BigInt64Array`... |
| the same containers of **anything else** (strings, booleans, tuples, typed arrays, bitsets, optionals, variants, other containers) | list | `T[]` |
| `std::map`, `std::multimap`, `std::unordered_map`, `std::unordered_multimap`, `std::flat_map` | list of (key, value) tuples | `[K, V][]`; `new Map(entries)` builds a `Map` from it |
| `std::optional<T>` | the value, or the `undefined` code | `T \| null` |
| `std::monostate` | the `undefined` code | `null` |
| `std::variant<A, B...>` | tuple (index, value) | `[0, A] \| [1, B]` |
| `std::expected<T, E>` | tuple (boolean, value or error) | `[true, T] \| [false, E]`; `[true, null]` for `std::expected<void, E>` |
| `std::stack`, `std::queue` | their container | as their container |
| `std::priority_queue` | its elements in the order they would be popped | as its container |
| a [named structure](#named-structures) | tuple of its fields | a labelled tuple: `[speed: number, title: string]` |
| `std::mdspan` of numbers (C++ to JavaScript only) | tuple (typed array, extents) | `[TypedArray, Uint32Array]` |

Containers nest: a `std::map<std::string, std::vector<std::optional<double>>>` is `[string, (number | null)[]][]`.
The TypeScript column is what `inspect::typescriptType<T>()` writes and what the **Functions** inspector shows.

## Named structures

A structure crosses the bridge once its members are described. No wire code is added: it is the tuple of its fields, in
the order of the description, and that order is the contract with the page.

```cpp
#include <webfront/WebFront.hpp>

struct Settings {
    int         speed{5};
    std::string title;
    std::vector<Point> path;             // another described structure, in a container
};

template <>
struct webfront::bridge::Struct<Settings> {
    static constexpr std::string_view name   = "Settings";
    static constexpr auto             fields = std::tuple{field("speed", &Settings::speed, 1, 10),   // inclusive bounds
                                                          field("title", &Settings::title), field("path", &Settings::path)};
};

app.cppFunction("applySettings", [](const Settings& settings) { /* ... */ });
```

- A field is any type of this page: scalars, strings, containers, optionals, other structures.
- A numeric field declared with bounds refuses a value outside them when it comes from the page: the Promise is rejected
  with `webfront.malformed` and the callback does not run. A tuple of another number of fields is refused likewise.
- `inspect::typescriptDeclaration<Settings>()` writes the declaration of the page, a labelled tuple, with the bounds in
  its comment. It declares the structures it holds too (name every structure of one file in one call,
  `typescriptDeclaration<A, B>()`); write it to a `.d.ts` file of the project and `wf check` verifies the page against the C++ type:

  ```ts
  /** speed: 1 to 10 */
  export type Settings = [speed: number, title: string, path: Point[]];
  ```

- The page reads the fields by position (`const [speed, title] = settings`); it does not receive an object with named
  properties, and a plain JavaScript object does not cross the bridge.
- A watch shows a described structure as a tuple whose members bear the names of its fields.

With C++26 reflection (GCC 16, `-std=c++26 -freflection`) the description is one line: every public non-static data member
is a field, in declaration order, and `[[=webfront::bridge::Range{1, 10}]]` bounds a numeric member.
A public bit-field is refused at compile time: use a plain member.

```cpp
template <> struct webfront::bridge::Struct<Settings> : Reflected<Settings> { };
```

These descriptions are independent of the [forms](FORMS.md) descriptors, whose fields are texts read and written by a
form and do not nest.

## Numbers

A container of numbers is a typed array chosen by the size and the signedness of its element: `long long` travels as
`std::int64_t`, `unsigned short` as `std::uint16_t`. A contiguous container (`std::vector`, `std::array`, `std::span`)
is lent to the frame without a copy; another one (`std::deque`, `std::set`) is copied once. A container of `bool` is a
list of booleans, and a container of `char` is refused: use `std::string` for text and `std::uint8_t` for bytes.

A C++ container of numbers accepts from the page the typed array of its element type, a `webFront.list([...])` of numbers
or a short plain array. 64-bit elements are `BigInt` values in JavaScript.

## From JavaScript

- `webFront.list(items)` sends an array as a list, of any length. A plain array is a tuple of at most 255 elements, which
  a C++ container also accepts.
- A `Set` is sent as the list of its values and a `Map` as the list of its entries.
- `null` and `undefined` are sent as the absence of a value, which only a `std::optional` (or `std::monostate`) accepts.
- A list, a set or a map from C++ arrives as an `Array`; an empty `std::optional` arrives as `null`.

## Rules the decoders enforce

- The elements of a list have shapes that agree: one kind of value, one typed array type, tuples of one arity whose fields
  agree, lists whose elements agree. An absent value agrees with anything and an empty list with any list. The
  alternatives held by the elements of a list of `std::variant` must therefore have one shape.
- A `std::set`, a `std::map` and their unordered and flat forms refuse a key given twice; the multi-containers keep it.
- A `std::array` refuses another number of elements than its size.
- Tuples and lists nest at most 32 deep inside a list element, in both codecs.
- A count larger than the bytes that follow is refused before anything is allocated, at every level of nesting. The
  message is bounded by the buffers policy's `maxMessageSize` (64 MiB by default).
- The C++ encoder keeps each element header, boolean and lone number in the policy's `functionCallBufferSize` (32 KiB by
  default): a list of more than about 3,600 optional numbers, or 10,000 strings, throws `http::BufferOverflowException`.
  Typed arrays do not use that buffer: prefer a container of numbers to a container of optional numbers for large data.

## What the frame borrows

The C++ encoder does not copy strings or contiguous numbers: it borrows them until the message is sent, which the call
that encodes does before it returns. A range that computes its elements (a view returning strings by value) is refused at
compile time; store its elements in a container first.

## Watching these structures

In the developer environment, `app.watch(name, source)` shows any of these containers as a tree in the **Watches**
panel, by pages, refreshed while the interface runs; see [Watches](WATCHES.md).
