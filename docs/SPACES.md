# Application spaces: several users in one server

A `WebFront` holds one set of C++ functions, page handlers and routes. An application that serves several independent users
from one process (one emulation per session URL `/s/<id>/`, for instance) gives each of them a **space**: its own
functions, handlers, broadcasts and routes, under a path prefix.

```cpp
#include <webfront/WebFront.hpp>

// Remote browsers: a wildcard bind lets only loopback origins open the bridge, so name the origin the pages come from.
webfront::WebFront app{webfront::WebFrontConfig{
    .address       = "0.0.0.0",
    .port          = "8080",
    .contentPolicy = {.bridgeAllowedOrigins = {"http://emulator.example:8080"}}}};
std::map<std::string, std::unique_ptr<webfront::WebFront::Space>, std::less<>> sessions;  // used on the server thread

app.spaces("/s/", [&](std::string_view id) -> std::optional<webfront::http::RouteReply> {
    if (!knownSession(id))
        return webfront::http::textReply(webfront::http::Response::notFound, "Unknown session\n");
    if (sessions.size() >= maxSessions)
        return webfront::http::textReply(webfront::http::Response::serviceUnavailable, "The server is full\n");
    auto space = std::make_unique<webfront::WebFront::Space>(app, "/s/", id);
    space->cppFunction("step", [&emulator = emulatorOf(id)] { return emulator.step(); });
    space->onUIStarted([](webfront::UI ui) { ui.jsFunction("hello")(std::string{"welcome"}); });
    sessions.emplace(id, std::move(space));
    return std::nullopt;  // created
});
```

## Where a page belongs

`app.spaces(prefix, resolver)` declares a family of spaces. An HTTP request or a WebSocket whose path starts with
`prefix + segment + "/"` belongs to the space `segment`. Every other path at or under the prefix belongs to the family
too and names no space: `/s/` alone, an invalid segment or an unsafe path is answered 404 (see below). Paths outside the
prefix, `/s` without its slash included, belong to the application as before.

- **Files.** The path without `prefix + segment` is served as it would be at the root: `/s/abc/index.html` is
  `index.html` of the document root (or the embedded files), `/s/abc/WebFront.js` the bridge. A page with relative
  URLs works at `/s/abc/` as at `/`. `/s/abc`, without the slash that relative URLs need, is redirected to `/s/abc/`.
- **The bridge.** `WebFront.js` opens its WebSocket on the directory of the page: `ws://host/s/abc/` for a page of
  `/s/abc/`, `ws://host/s/abc/sub/` for a page of `/s/abc/sub/`. The server takes the space from the first segment after
  the prefix, so both pages belong to `abc`. `ui.path()` gives the path of the WebSocket within the space (`/` and
  `/sub/` here); outside the spaces, the whole path (`/` for a page at the root, `/app/` for one of `/app/`). The client
  chooses that path: it locates the page and proves nothing.
- **Routes.** `space.addRoute("/data/", handler)` answers `/s/abc/data/...`; the handler receives the path within the
  space (`RouteRequest::path` starts with `/data/`). Under a space, its routes come first, then the application's, then
  the files.

## The resolver

The resolver is called on the server context for a segment that has no space yet, for a page as for its WebSocket. It
either creates the space (`Space{app, prefix, segment}`, which the application owns) and returns nothing, or returns the
reply that refuses it, which reaches the browser as it is. Returning nothing without creating the space answers 404.
A navigation shows the refusal's body; a refused WebSocket does not, because the `WebSocket` API gives the page neither
the status nor the body, only a failed connection (`webFront.ready` rejects). A page that must explain a refusal to its
user asks the server over HTTP (a `fetch` of a route of the application), not through the bridge. A
space may also be created beforehand, outside the resolver, when the application knows its sessions in advance.

Every target at or under the prefix belongs to the family, the prefix alone (`/s/`) included: none falls through to the
application. A segment that cannot name a space (empty, `.`, or holding `..`, a decoded `/`, `\` or control character)
and a target that is not a safe path are answered 404 without calling the resolver, for a page as for a WebSocket. The
segment is cut before it is decoded, so `/s/alpha%2Fdata/` names no space and never reaches `alpha`. Creating a space
applies the same rule, so every space that can be created is reachable.

## A session lobby

A multi-session application often hands out sessions at its root: `GET /` creates one and redirects to it. The root path
belongs to the application, not to the spaces, so `app.addRootRoute(handler)` answers `/` (and only it, any query
included) before the file providers would serve `index.html`, while `/s/<id>/` keeps serving that same `index.html` for
each space. A `303 See Other` sends the browser to the new session without being cached, so that each visit of `/` gets
its own (a `301` would send every later visit to the first session):

```cpp
auto lobby = app.addRootRoute([&](const webfront::http::RouteRequest&) {
    return webfront::http::redirectReply(webfront::http::Response::seeOther, "/s/" + newSessionId() + "/");
});
```

The handler runs on a worker thread of the server, not on its context: guard what it shares with the resolver. `GET` and
`HEAD` reach it, other methods get 405 (or `POST` with `RouteOptions::postBodyLimit`). `/index.html` and every other path
keep their routing, and a single root route can exist at a time. Only the application has one: a space (`WebFront::Space`) registers routes under its own prefix, never `/`. Without one, `/` serves `index.html` as before.

## What a space offers

A space has the members of the application that concern its pages, with the same signatures, and its `UI` type is the
application's: code templated on the application type (`template <typename App> class Bridge`) attaches to a space
unchanged.

| Member | Scope |
|---|---|
| `cppFunction`, `hasCppFunction` | The space's pages. A function of the application stays visible to every space; the space's own of the same name takes precedence. |
| `onUIStarted`, `subscribeUIStarted`, `subscribeUIClosed` | The space's pages, after (started) or before (closed) the application's handlers, which see every page. |
| `broadcast`, `forEachUI`, `connectedBrowsers` | The space's pages only. The application's reach every page, those of the spaces included. |
| `addRoute` | Paths under the space, relative to it. |
| `onLastUIClosed` | Called once each time the last connected page of the space closes. |
| `spawn`, `resumeAfter` | The application's: tasks outside the space's lifetime. |

`UI::jsFunction`, `UI::document()` and the other members of a UI work as for any page.

## Lifetime

The application decides when a space ends. `onLastUIClosed` tells it that the last page closed (a reload closes the page
and opens it again a moment later), so the usual pattern keeps the space through a grace delay. Each emptying stops the
previous timer before it starts a new one: the delay always counts from the last closure, and a page that came back and
left again gets the full delay.

```cpp
using Sessions = std::map<std::string, std::unique_ptr<webfront::WebFront::Space>, std::less<>>;
using Timers   = std::map<std::string, webfront::TaskHandle, std::less<>>;
Timers graceTimers;  // used on the server thread, like `sessions`

webfront::Task endAfterGrace(webfront::WebFront& app, Sessions& sessions, Timers& timers, std::string id) {
    co_await app.resumeAfter(std::chrono::seconds(30));  // a stopped timer ends here: the rest never runs
    timers.erase(id);
    if (auto found = sessions.find(id); found != sessions.end() && found->second->connectedBrowsers() == 0)
        sessions.erase(found);  // destroys the space, on the server thread
}

space->onLastUIClosed([&app, &sessions, id = std::string(id)] {
    if (auto previous = graceTimers.find(id); previous != graceTimers.end())
        previous->second.requestStop();
    graceTimers[id] = app.spawn(endAfterGrace(app, sessions, graceTimers, id));
});
```

Destroying a space closes its pages (the application's `subscribeUIClosed` handlers are told; the space's own handlers
are released first and are not), unregisters its functions and routes, and lets the resolver decide again for its segment.
A space destroyed by one of its own handlers calls none of its handlers that would have followed, nor `onLastUIClosed`.
A space's route handlers and the bodies of their replies run on the server's workers, not on the server thread: destroying
the space waits for those running, so neither may wait for the server thread. A request that reaches a destroyed space's
route afterwards is not found, and a body that is still streaming ends early. A WebSocket joins the space resolved for its
request: if that space is destroyed before the upgrade completes, the connection is closed, even when another space has
taken the segment meanwhile.
Destroy a space on the server thread, where its callbacks run (in a task of `app.spawn`, in `onLastUIClosed`, in a
callback), or at a time when none of its callbacks can run; destroy the spaces before their application.

## Limits

- The read grants of `UI::grantRead` and the PTY pages belong to the application: a space has no `addReadRoute`.
- A space isolates what WebFront dispatches. It is not a security boundary between users of one process: the session
  identifier in the URL is the only thing that selects a space, so an application that must keep sessions private
  chooses unguessable identifiers or checks the user in its callbacks and routes. The resolver is no access check: it
  runs only for a segment that has no space yet, and every later request to an existing space (its pages, its WebSocket,
  its routes) reaches it without calling the resolver again.
  WebFront's logs show a space's segment masked (`/s/*/index.html`), and never the error message of a resolver, of an
  invalid refusal, or of a route handler, a reply body or a file provider serving a space, which may quote it; the application's own logs are its business. `app.addSecretPrefix(prefix)` masks a segment so outside the
  spaces, and within a space as it reads its paths (`docs/HTTP_ASSETS.md`). The browser's default referrer policy sends only
  the origin to another site, but a less strict effective policy (an older engine, a page that loosens it) sends the
  segment in `Referer`; `contentPolicy.referrerPolicy = "no-referrer"` forbids it explicitly
  (`docs/CONTENT_POLICY.md#deployment-headers`).
- `onLastUIClosed` counts connected pages: a space that no page ever reached is not reported, and the application ends
  it with its own timeout.
