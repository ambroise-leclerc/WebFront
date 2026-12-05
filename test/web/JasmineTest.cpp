// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2023-05-12
//
// WebFront — tests/web
// Role: The C++ callbacks of the Jasmine browser integration specs (webtest): bridge types, errors, lists and limits.
// Thread: ui-loop | Alloc: unrestricted
// LLM: real-browser test; the process status is that of wf test, or 1 if a call was not observed

// The browser integration test: the specs of test/web/suite run under `wf test` in the developer environment of an
// application that registers the C++ callbacks they call. Usage is that of webfront-wf (test/driver/WfDriver.hpp), e.g.
//   webtest --project <copy of test/web/suite, after wf install> --registry-dir <registry> -- test --timeout 120
// The status is that of `wf test`, and 1 when the specs passed but C++ did not observe every call they make.

#include <webfront/components/forms/Form.hpp>
#include <webfront/PtyPage.hpp>
#include <webfront/system/FileSystem.hpp>
#include <webfront/tooling/Logger.hpp>
#include <webfront/WebFront.hpp>

#ifdef WEBFRONT_TEST_TLS_FIXTURE
    #include <webfront/tls/Server.hpp>
#endif

#include "../../examples/host-loop/HostLoopUI.hpp"
#include "../../examples/life/react/LifeReact.hpp"
#include "../driver/WfDriver.hpp"
#include "../unit/BridgeStructsFixture.hpp"
#include "../unit/FormsSettings.hpp"
#include "RejectedWebSocketServer.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <exception>
#include <expected>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <variant>
#include <vector>

using namespace std;
using namespace webfront;

namespace {

constexpr string_view cppToJsToken{"cpp-to-js-token"};
constexpr string_view jsToCppToken{"js-to-cpp-token"};

/// A string wrapped in `Levels` one-field tuples: the deepest list element the bridge accepts has 32 of them.
template <int Levels>
struct Nested {
    using type = tuple<typename Nested<Levels - 1>::type>;
};
template <>
struct Nested<0> {
    using type = string;
};

struct TestState {
    atomic<bool> browserReady{false};
    atomic<bool> domDocumentObserved{false};
    atomic<bool> domAwaitObserved{false};
    atomic<bool> domBatchSent{false};
    atomic<bool> domRejectionObserved{false};
    atomic<bool> domEventsObserved{false};
    atomic<bool> formsObserved{false};
    atomic<bool> jsToCppObserved{false};
    atomic<bool> jsExtendedFrameObserved{false};
    atomic<bool> jsArraysObserved{false};
    atomic<bool> jsTupleObserved{false};
    atomic<bool> cppResultObserved{false};
    atomic<bool> senderResultsObserved{false};
    atomic<bool> senderCancellationObserved{false};
    atomic<bool> specsFinished{false};
    atomic<bool> hostLoopEnded{false};
    atomic<bool> hostLoopStoppedByPage{false};
    atomic<bool> subscriberNotified{false};
};

// The pages the specs fetch or embed (origin probes, a path containing a plus), served from the project directory.
class TestPages {
public:
    explicit TestPages(const filesystem::path& project) : root(project / "pages") { }

    optional<fs::File> open(filesystem::path file) const {
        if (file.relative_path() == "embedded-fallback.html")
            return fs::IndexFS::open("index.html");
        if (file.relative_path().parent_path() == "nested-fallback")
            return fs::IndexFS::open(file.filename());
        try {
            const auto path = developer::projectPath(root, file.relative_path().generic_string());
            ifstream   stream(path, ios::binary);
            if (stream && filesystem::is_regular_file(path))
                return fs::File{std::move(stream)};
        } catch (const exception&) { }
        return {};
    }

private:
    filesystem::path root;
};

// CMake chooses an embedded frontend; the same specs run under CEF/Xvfb, WebKitGTK, WebView2 and WKWebView.
#ifndef WEBFRONT_TEST_FRONTEND
    #define WEBFRONT_TEST_FRONTEND webfront::frontend::CEFFrontend
#endif
#ifdef WEBFRONT_TEST_TLS_FIXTURE
using TestNet = webfront::tls::Server;
#else
using TestNet = NetProvider;
#endif
using TestWF = DeveloperAppWithNetwork<TestNet, testdriver::DriverFrontend<WEBFRONT_TEST_FRONTEND>, testdriver::DriverFS, TestPages>;

class BrowserIntegrationTest {
public:
    using Pages       = TestPages;
    using Application = TestWF;

    ~BrowserIntegrationTest() {
        joinHostLoop();
        joinBitsetFutureChecks();
        error_code ignored;
        if (!mediaFile.empty())
            filesystem::remove(mediaFile, ignored);
    }

    void configureApplication(WebFrontConfig& config) {
        config.contentPolicy.allowMissingOrigin = false;
        config.allowPtyPages                    = true;
#ifdef WEBFRONT_TEST_TLS_FIXTURE
        const filesystem::path fixture(WEBFRONT_TEST_TLS_FIXTURE);
        config.tlsCredentials      = make_shared<tls::Credentials>(fixture / "cert.pem", fixture / "key.pem");
        config.remoteFileTransport = RemoteFileTransport::httpsByDeployment;
#endif
    }

    /// Registers the callbacks of the specs before the page opens; the rejecting WebSocket server starts after the CEF
    /// subprocesses have dispatched (driver main), in the browser process.
    void configure(TestWF& app) {
        log::info("Starting automated Jasmine browser integration test");
        webFront = &app;
        app.cppFunction("expectedProtocol", [] {
            return networking::secureTransport<TestNet> ? "https:"s : "http:"s;
        });
        rejectedWebSocket.emplace();
        registerCallbacks();
        registerPtyPage(app,
                        {
#ifdef _WIN32
                            .argv = {"cmd.exe", "/d", "/q"},
#else
                            .argv = {"sh", "-i"},
#endif
                            .directory   = {},
                            .environment = {{"WF_PTY_MARKER", "WEBFRONT_PTY_OK"}},
                            .size        = {}
        });
        registerBitsetCallbacks();
        registerListCallbacks();
        registerWatchCallbacks();
        lifeReactSubscription = demo::installLifeReact(app);
        registerHostLoop(app);
        registerMediaRoute(app);
        registerReadRoute(app);
        registerSpaces(app);
        streamRoute = app.addRoute("/webfront/services/test-stream/", [](const http::RouteRequest& request) {
            if (request.query.find("fail=1") != std::string_view::npos)
                throw std::runtime_error("route failure requested by the spec");
            std::uint64_t size = 0;
            if (const auto at = request.query.find("size="); at != std::string_view::npos)
                size = std::stoull(std::string(request.query.substr(at + 5)));
            http::RouteReply reply;
            reply.headers.emplace_back("Content-Type", "application/octet-stream");
            reply.headers.emplace_back("Cache-Control", "no-store");
            reply.contentLength = size;
            reply.body          = [size, produced = std::uint64_t{0}](std::span<char> out) mutable {
                const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(out.size(), size - produced));
                for (std::size_t index = 0; index < count; ++index)
                    out[index] = static_cast<char>((((produced + index) * 7) + 3) % 251);
                produced += count;
                return count;
            };
            return reply;
        });
    }

    /// The spaces of spaces-specs.mjs (#671): a page loaded under /s/<name>/ reaches the function of its own space only, and
    /// reads the path its bridge connected from (#672).
    void registerSpaces(TestWF& app) {
        app.spaces("/s/", [this, &app](std::string_view segment) -> std::optional<http::RouteReply> {
            if (segment != "alpha" && segment != "beta")
                return http::textReply(http::Response::notFound, "Unknown session\n");
            auto space = std::make_unique<TestWF::Space>(app, "/s/", segment);
            space->cppFunction("spaceName", [name = std::string(segment)] {
                return name;
            });
            // The path of the page's bridge within its space (#672): "/sub/" for a page of /s/alpha/sub/.
            space->cppFunction("bridgePath", [](TestWF::UI ui) {
                return ui.path();
            });
            spaces.emplace(segment, std::move(space));
            return std::nullopt;
        });
    }

    /// The status of `wf test` (the specs), unless the specs passed and C++ did not observe every call they make.
    int finish(int status) {
        joinHostLoop();
        joinBitsetFutureChecks();
        if (status != 0) {
            log::error("wf test did not pass (status {})", status);
            return status;
        }
        if (!shutdownDocument || shutdownDocument->valid() || shutdownNode.valid()) {
            log::error("DOM handles remained valid after application shutdown");
            return 1;
        }
        for (auto& [id, store] : reactStores) {
            if (store.valid())
                return 1;
            try {
                store.set({0, "after shutdown"});
                return 1;
            } catch (const std::runtime_error&) { }
        }
        try {
            shutdownDocument->text("after shutdown");
            return 1;
        } catch (const std::runtime_error&) { }
        return result();
    }

private:
    TestWF*                           webFront{};
    atomic<bool>                      echoHeld{false};  // heldEcho answers once releaseHeldEcho cleared it
    atomic<int>                       abandonedCalls{0};
    optional<RejectedWebSocketServer> rejectedWebSocket;
#ifndef WEBFRONT_TEST_TLS_FIXTURE  // the specs of a second server are left to the plain variants
    /// A second application a spec stops and starts again on the same port, to reconnect a bridge to it.
    struct Restartable {
        webfront::WebFront app;
        thread             server;
        explicit Restartable(webfront::WebFrontConfig config) : app(std::move(config)) {
            app.cppFunction("pageId", [](webfront::WebFront::UI ui) {
                return ui.pageId();
            });
            app.cppFunction("never", []() -> ResultTask<void> {
                co_await webfront::networking::ex::just_stopped();
            });
            server = thread{[this] {
                app.run();
            }};
        }
        ~Restartable() {
            app.stop();
            server.join();
        }
    };
    optional<Restartable> restartable;
#endif
    optional<TaskHandle> cancelledTask;
    TestState            state;
    // The spaces of spaces-specs.mjs, created by the resolver on the server context; destroyed after the application.
    std::map<std::string, std::unique_ptr<TestWF::Space>, std::less<>> spaces;
    // Accessed only by callbacks on the server context. finish() runs after WfDriver joins app.shutdown().
    std::map<std::uint32_t, std::string> domRejections;
    std::array<std::uint32_t, 6>         domEventCounts{};
    std::map<WebLinkId, dom::Node>       documentTexts, documentInputs;
    std::map<WebLinkId, TaskHandle>      documentReads;
    // What inspector-specs.mjs watches (#682). The handles are declared last: destroyed before what their sources read.
    struct WatchedFixture {
        vector<string> rows;
        string         text;
        inspect::Watch rowsWatch, textWatch;
    } watched;
    // The forms of #383 built for each browser, with the object their events write.
    struct FormsFixture {
        std::shared_ptr<forms_fixture::Settings>  object;
        forms::Form<forms_fixture::Settings>      form;
        forms::Inspector<forms_fixture::Settings> inspector;
    };
    std::map<WebLinkId, FormsFixture>                                                     formsFixtures;
    std::map<WebLinkId, bool>                                                             documentCancelled;
    std::map<WebLinkId, TaskHandle>                                                       documentAwaits;
    std::map<WebLinkId, bool>                                                             awaitCancelled;
    optional<dom::Document<TestWF::UI>>                                                   shutdownDocument;
    dom::Node                                                                             shutdownNode;
    optional<TestWF::UI>                                                                  connectedUI;
    UISubscription                                                                        uiSubscription;
    UISubscription                                                                        lifeReactSubscription;
    http::RouteTable::Registration                                                        streamRoute, mediaRoute;
    ReadRoute                                                                             readRoute;
    filesystem::path                                                                      mediaFile;
    mutex                                                                                 mediaMutex;
    vector<string>                                                                        mediaRanges;
    std::map<WebLinkId, react::Store<TestWF::UI, std::tuple<std::uint32_t, std::string>>> reactStores;
    UISubscription                                                                        closedDomSubscription;
    std::map<WebLinkId, bool>                                                             closedDocumentRejected;
    future<string>                                                                        cppResult;
    jthread                                                                               bitsetFutureThread;
    static constexpr chrono::seconds                                                      cppResultWaitTimeout{10};

    // The host of examples/host-loop, with its loop on a thread of this program as the example runs it beside a native
    // window. The page of the example is added on request of its specs, which also stop the loop from its button.
    boing::Host hostLoop{
        {boing::Engine::cpu, false, false, 0},
        2
    };
    jthread hostLoopThread;

    void registerHostLoop(TestWF& app) {
        boing::install(app, hostLoop);
        app.cppFunction("hostLoopTest.mount", [](TestWF::UI ui) {
            ui.addScript(boing::page);
        });
        app.cppFunction("hostLoopTest.ended", [this] {
            return state.hostLoopEnded.load();
        });
        hostLoopThread = jthread([this] {
            hostLoop.run();
            state.hostLoopEnded = true;
        });
    }

    /// No call of the loop into WebFront may still run when the application shuts down.
    void joinHostLoop() {
        hostLoop.stop();
        if (hostLoopThread.joinable())
            hostLoopThread.join();
    }

    void joinBitsetFutureChecks() {
        if (bitsetFutureThread.joinable())
            bitsetFutureThread.join();
    }

    const array<uint8_t, 2>  cppU8{0, 255};
    const array<int8_t, 2>   cppI8{-128, 127};
    const array<uint16_t, 2> cppU16{0, 65535};
    const array<int16_t, 2>  cppI16{-32768, 32767};
    const array<uint32_t, 2> cppU32{0, 0xffffffffu};
    const array<int32_t, 2>  cppI32{numeric_limits<int32_t>::min(), numeric_limits<int32_t>::max()};
    const array<uint64_t, 2> cppU64{0, numeric_limits<uint64_t>::max()};
    const array<int64_t, 2>  cppI64{numeric_limits<int64_t>::min(), numeric_limits<int64_t>::max()};
    const array<float, 2>    cppFloat{-1.5F, 42.25F};
    const array<double, 2>   cppDouble{-1.5, 42.25};

    static void expectBitsetReady(future<bitset<9>>& value, string_view context) {
        if (value.wait_for(cppResultWaitTimeout) != future_status::ready)
            throw logic_error(string(context) + " timed out");
    }

    static void expectBitset(future<bitset<9>>& value, const bitset<9>& expected) {
        expectBitsetReady(value, "Bitset future");
        if (value.get() != expected)
            throw logic_error("Bitset future returned incorrect bits");
    }

    static void expectRejected(future<bitset<9>>& value, int kind) {
        const auto context = "Malformed bitset future for case " + to_string(kind);
        expectBitsetReady(value, context);
        try {
            static_cast<void>(value.get());
        } catch (const runtime_error&) {
            return;
        }
        throw logic_error(context + " succeeded");
    }

    using BitsetFutures = array<future<bitset<9>>, 4>;

    void startBitsetFutureChecks(TestWF::UI ui) {
        // Resolve links and dispatch on the server context, alongside connection insertion.
        BitsetFutures values;
        values.front() = ui.jsFunction<bitset<9>>("webfrontTests.bitsetEcho")(bitset<9>{0x181}, true);
        for (size_t kind = 0; kind < values.size() - 1; ++kind)
            values[kind + 1] = ui.jsFunction<bitset<9>>("webfrontTests.bitsetBad")(kind, true);
        bitsetFutureThread = jthread([this, ui, values = std::move(values)]() mutable {
            checkBitsetFutures(ui, std::move(values));
        });
    }

    void checkBitsetFutures(TestWF::UI ui, BitsetFutures values) {
        bool passed = false;
        try {
            // Wait off the server context so it remains free to deliver any response order.
            expectBitset(values.front(), bitset<9>{0x181});
            for (size_t kind = 0; kind < values.size() - 1; ++kind)
                expectRejected(values[kind + 1], static_cast<int>(kind));
            passed = true;
        } catch (const exception& error) {
            log::error("Bitset future checks failed: {}", error.what());
        }
        webFront->spawn(reportBitsetFutureChecks(ui, passed));
    }

    Task reportBitsetFutureChecks(TestWF::UI ui, bool passed) {
        try {
            ui.jsFunction("webfrontTests.bitsetFutureChecksFinished")(passed);
        } catch (const exception& error) {
            log::error("Cannot report bitset future checks: {}", error.what());
        }
        co_return;
    }

    Task checkBitsetResults(TestWF::UI ui) {
        bool passed = false;
        try {
            const auto result = co_await ui.jsFunctionSender<bitset<9>>("webfrontTests.bitsetEcho")(bitset<9>{0x181});
            if (result != bitset<9>{0x181})
                throw logic_error("Bitset sender returned incorrect bits");
            for (int kind = 0; kind < 3; ++kind) {
                bool rejected = false;
                try {
                    co_await ui.jsFunctionSender<bitset<9>>("webfrontTests.bitsetBad")(kind);
                } catch (const runtime_error&) {
                    rejected = true;
                }
                if (!rejected)
                    throw logic_error("Malformed bitset sender succeeded for case " + to_string(kind));
            }
            passed = true;
        } catch (const exception& error) {
            log::error("Bitset sender checks failed: {}", error.what());
        }
        ui.jsFunction("webfrontTests.bitsetChecksFinished")(passed);
    }

    Task checkSenderResults(TestWF::UI ui) {
        const auto value = co_await ui.jsFunctionSender<string>("webfrontTests.senderValue")("from-sender");
        co_await ui.jsFunctionSender("webfrontTests.senderVoid")();
        bool exceptionObserved = false;
        try {
            co_await ui.jsFunctionSender<string>("webfrontTests.senderThrows")();
        } catch (const runtime_error& error) {
            exceptionObserved = string_view(error.what()) == "sender browser failure";
        }
        state.senderResultsObserved = value == "sender:from-sender" && exceptionObserved;
        ui.jsFunction("webfrontTests.senderChecksFinished")(state.senderResultsObserved.load());
    }

    struct CancellationNotice {
        TestWF::UI    ui;
        atomic<bool>& observed;
        bool          cancelled{true};
        ~CancellationNotice() {
            if (!cancelled)
                return;
            observed = true;
            ui.jsFunction("webfrontTests.senderWasCancelled")();
        }
    };

    Task awaitCancelledSender(TestWF::UI ui) {
        CancellationNotice notice{ui, state.senderCancellationObserved};
        try {
            co_await ui.jsFunctionSender<string>("webfrontTests.senderSlow")();
            notice.cancelled = false;
        } catch (...) {
            notice.cancelled = false;
            throw;
        }
        throw runtime_error("Cancelled browser sender resumed with a result");
    }

    using Record = tuple<string, double, bool, vector<uint8_t>>;

    /// Answers once `holding` is false; after thirty seconds at most, so that a failed spec does not keep the call for ever.
    static ResultTask<string> heldEcho(TestWF* app, string value, atomic<bool>* holding) {
        for (int waits = 0; waits < 3000 && holding->load(); ++waits)
            co_await app->resumeAfter(chrono::milliseconds(10));
        co_return "held:" + value;
    }
    /// Never answers by itself (thirty seconds at most): `ended` counts the tasks destroyed, so that a spec sees that
    /// abandoning the call stopped it.
    static ResultTask<string> abandonable(TestWF* app, atomic<int>* ended) {
        struct Ended {
            atomic<int>& count;
            ~Ended() {
                ++count;
            }
        } onEnd{*ended};
        for (int waits = 0; waits < 3000; ++waits)
            co_await app->resumeAfter(chrono::milliseconds(10));
        co_return "never abandoned";
    }
    /// The code `co_await` fails with when the page's function never answers within the delay of the call.
    static ResultTask<string> unansweredByBrowser(TestWF::UI ui) {
        string code = "answered";
        try {
            static_cast<void>(co_await ui.jsFunctionSender<int>("neverAnswers").timeout(chrono::milliseconds(50))());
        } catch (const BridgeError& error) {
            code = error.code();
        }
        co_return code;
    }
    /// The numbers from 0 to `count` - 1, then a failure when `failure` is not empty.
    static Stream<uint32_t> countingStream(uint32_t count, string failure) {
        return {[count, failure](StreamWriter<uint32_t> out) -> ResultTask<void> {
            for (uint32_t value = 0; value < count; ++value)
                co_await out.write(value);
            if (!failure.empty())
                throw BridgeError("stream:failed", failure);
        }};
    }
    /// Numbers without end (thirty seconds at most): `ended` counts the producers destroyed.
    static Stream<uint32_t> endlessStream(TestWF* app, atomic<int>* ended) {
        return {[app, ended](StreamWriter<uint32_t> out) -> ResultTask<void> {
            struct Ended {
                atomic<int>& count;
                ~Ended() {
                    ++count;
                }
            } onEnd{*ended};
            for (uint32_t value = 0; value < 3000; ++value) {
                co_await out.write(value);
                co_await app->resumeAfter(chrono::milliseconds(10));
            }
        }};
    }
    static ResultTask<string> deferredEcho(TestWF* app, string value, int delayMs) {
        co_await app->resumeAfter(chrono::milliseconds(delayMs));
        co_return "deferred:" + value;
    }
    static ResultTask<string> deferredFailure(TestWF* app, string reason) {
        co_await app->resumeAfter(chrono::milliseconds(20));
        if (!reason.empty())  // always: a value-returning coroutine needs a co_return and no unreachable code (MSVC)
            throw BridgeError("late:failure", reason);
        co_return reason;
    }

    /// The watches that inspector-specs.mjs reads (#682). They are declared by a call of the specs, once bootstrap has
    /// enabled the inspectors; their objects are touched by the server thread only, as the callbacks are.
    void registerWatchCallbacks() {
        webFront->cppFunction("watchFixture.declare", [this] {
            watched.rows.clear();
            for (int index = 0; index < 500; ++index)
                watched.rows.push_back("row " + to_string(index));
            watched.text.clear();
            while (watched.text.size() < 100'000)
                watched.text += "h\xC3\xA9llo \xE2\x82\xAC ";  // characters of 1, 2 and 3 bytes
            watched.rowsWatch = webFront->watch("suite.rows", [this](inspect::Visit<vector<string>> visit) {
                visit(watched.rows);
            });
            watched.textWatch = webFront->watch("suite.text", [this](inspect::Visit<const string> visit) {
                visit(watched.text);
            });
            return tuple{static_cast<double>(watched.rowsWatch.id()), static_cast<double>(watched.textWatch.id())};
        });
        webFront->cppFunction("watchFixture.changeAll", [this](const string& prefix) {
            for (size_t index = 0; index < watched.rows.size(); ++index)
                watched.rows[index] = prefix + ' ' + to_string(index);
        });
        webFront->cppFunction("watchFixture.row", [this](double index) {
            return watched.rows.at(static_cast<size_t>(index));
        });
        webFront->cppFunction("watchFixture.remove", [this] {
            watched.rowsWatch.reset();
            watched.textWatch.reset();
        });
    }

    void registerListCallbacks() {
        webFront->cppFunction("deepEcho", [](const vector<Nested<32>::type>& value) {
            return value;
        });
        webFront->cppFunction("abandonable", [this] {
            return abandonable(webFront, &abandonedCalls);
        });
        webFront->cppFunction("abandonedCalls", [this] {
            return abandonedCalls.load();
        });
        webFront->cppFunction("unansweredByBrowser", [](TestWF::UI ui) {
            return unansweredByBrowser(ui);
        });
        webFront->cppFunction("countingStream", [](uint32_t count, const string& failure) {
            return countingStream(count, failure);
        });
        webFront->cppFunction("endlessStream", [this] {
            return endlessStream(webFront, &abandonedCalls);
        });
        webFront->cppFunction("publishingStream", [](uint32_t count) {
            return Stream<uint32_t>{[count](StreamWriter<uint32_t> out) -> ResultTask<void> {
                for (uint32_t value = 0; value < count; ++value)
                    co_await out.publish(value);
            }};
        });
#ifndef WEBFRONT_TEST_TLS_FIXTURE
        webFront->cppFunction("restartableStart", [this](const string& port, const string& origin) {
            restartable.reset();
            webfront::WebFrontConfig config{.port = port};
            config.contentPolicy.bridgeAllowedOrigins = {origin};
            restartable.emplace(std::move(config));
            return string{restartable->app.port()};
        });
        webFront->cppFunction("restartableStop", [this] {
            restartable.reset();
        });
#endif
        webFront->cppFunction("deferredEcho", [this](string value, int delayMs) {
            return deferredEcho(webFront, std::move(value), delayMs);
        });
        // A call that stays pending until the spec releases it: the state of the bridge shows it meanwhile (#684).
        webFront->cppFunction("heldEcho", [this](string value) {
            echoHeld = true;
            return heldEcho(webFront, std::move(value), &echoHeld);
        });
        webFront->cppFunction("releaseHeldEcho", [this] {
            echoHeld = false;
        });
        webFront->cppFunction("deferredFailure", [this]() {
            return deferredFailure(webFront, "rejected after a delay");
        });

        webFront->cppFunction("listEcho", [](const vector<string>& value) {
            return value;
        });
        webFront->cppFunction("recordsEcho", [](const vector<Record>& value) {
            return value;
        });
        webFront->cppFunction("listFromCpp", [](size_t count) {
            vector<string> entries;
            entries.reserve(count);
            for (size_t index = 0; index < count; ++index)
                entries.push_back("entry-" + to_string(index));
            return entries;
        });
        webFront->cppFunction("pageFromCpp", []() {
            return tuple<vector<string>, string>{
                {"a", "b"},
                "cursor"
            };
        });
        webFront->cppFunction("heterogeneousList", [](const vector<string>&) { });
        registerContainerCallbacks();
    }

    using Series = map<string, vector<optional<double>>>;
    using Choice = variant<monostate, double, string>;

    /// The containers of the standard library in both directions (#757): each callback gives back what it received.
    void registerContainerCallbacks() {
        webFront->cppFunction("seriesEcho", [](const Series& value) {
            return value;
        });
        webFront->cppFunction("tableEcho", [](const vector<vector<string>>& value) {
            return value;
        });
        webFront->cppFunction("setEcho", [](const set<string>& value) {
            return value;
        });
        webFront->cppFunction("dequeEcho", [](const deque<int32_t>& value) {
            return value;
        });
        webFront->cppFunction("flagsEcho", [](const vector<bool>& value) {
            return value;
        });
        webFront->cppFunction("multimapEcho", [](const multimap<int, string>& value) {
            return value;
        });
        webFront->cppFunction("optionalEcho", [](const optional<string>& value) {
            return value;
        });
        webFront->cppFunction("choiceEcho", [](const Choice& value) {
            return value;
        });
        webFront->cppFunction("expectedFromCpp", [](bool succeed) {
            return succeed ? expected<vector<int32_t>, string>{vector<int32_t>{1, 2, 3}} : expected<vector<int32_t>, string>{unexpect, "refused"};
        });
        // A named structure (#756): the tuple of its fields, checked against its bounds when it comes from the page.
        webFront->cppFunction("settingsEcho", [](const bridge_fixture::Settings& value) {
            return value;
        });
        webFront->cppFunction("pointsFromCpp", [] {
            return vector<bridge_fixture::Point>{
                {1,  2},
                {3, -4}
            };
        });
        webFront->cppFunction("priorityFromCpp", [] {
            priority_queue<int32_t> queue;
            for (const int32_t value : {2, 9, 4})
                queue.push(value);
            return queue;
        });
    }

    /// C++ -> JavaScript: a map of lists of optional numbers and a set as arguments and as results of the browser's callback.
    Task checkContainers(TestWF::UI ui) {
        bool passed = false;
        try {
            const Series series{
                {"a", {1.5, nullopt}},
                {"b",             {}}
            };
            const set<string> names{"x", "y"};
            const auto        echoedSeries      = co_await ui.jsFunctionSender<Series>("webfrontTests.seriesEcho")(series);
            const auto        echoedNames       = co_await ui.jsFunctionSender<set<string>>("webfrontTests.setEcho")(names);
            const auto        absent            = co_await ui.jsFunctionSender<optional<string>>("webfrontTests.nullValue")();
            bool              duplicateRejected = false;
            try {
                co_await ui.jsFunctionSender<set<string>>("webfrontTests.duplicateKeys")();
            } catch (const runtime_error&) {
                duplicateRejected = true;
            }
            passed = echoedSeries == series && echoedNames == names && !absent.has_value() && duplicateRejected;
        } catch (const exception& error) {
            log::error("Container checks failed: {}", error.what());
        }
        ui.jsFunction("webfrontTests.containerChecksFinished")(passed);
    }

    /// "<code>|<message>" of the BridgeError that the browser function `name` raises, called with `argument` if any, or
    /// "resolved". Literals, not strings: no temporary may live in a co_await expression (GCC coroutine ICE).
    static ResultTask<string> rejectionOf(TestWF::UI ui, const char* name, const char* argument = nullptr) {
        try {
            if (argument)
                co_await ui.jsFunctionSender<string>(name)(argument);
            else
                co_await ui.jsFunctionSender<string>(name)();
        } catch (const BridgeError& error) {
            co_return error.code() + "|" + error.what();
        }
        co_return "resolved";
    }

    /// C++ -> JavaScript: the code of a rejection of the browser reaches C++, and an application cannot forge a reserved one.
    Task checkErrorCodes(TestWF::UI ui) {
        bool passed = false;
        try {
            const auto codeIs = [](const string& rejection, string_view code) {
                return rejection.starts_with(string(code) + "|");
            };
            const auto application = co_await rejectionOf(ui, "webfrontTests.rejectWithCode", "quota:exceeded");
            const auto reserved    = co_await rejectionOf(ui, "webfrontTests.rejectWithCode", "webfront.cancelled");
            const auto missing     = co_await rejectionOf(ui, "webfrontTests.noSuchFunction");
            const auto longOne     = co_await rejectionOf(ui, "webfrontTests.rejectLong");
            const auto plain       = co_await rejectionOf(ui, "webfrontTests.senderThrows");
            // The 80000-byte message is cut to 65534 bytes, before the character that straddles 65535.
            passed = application == "quota:exceeded|failure quota:exceeded" && codeIs(reserved, bridge_code::generic) && codeIs(missing, bridge_code::notFound)
                     && codeIs(plain, bridge_code::generic) && codeIs(longOne, "long") && longOne.size() == string_view("long|").size() + 65534;
        } catch (const exception& error) {
            log::error("Error code checks failed: {}", error.what());
        }
        ui.jsFunction("webfrontTests.errorChecksFinished")(passed);
    }

    /// C++ -> JavaScript: a list of strings and a list of records as arguments and as the result of the browser's callback.
    Task checkLists(TestWF::UI ui) {
        bool passed = false;
        try {
            const vector<string> names{"alpha", "", string(70000, 'z'), "\xe2\x82\xac"};
            const auto           echoed = co_await ui.jsFunctionSender<vector<string>>("webfrontTests.listEcho")(names);
            const vector<Record> records{
                {"a.txt", 12.5,  true, {1, 2, 3}},
                {    "b",    0, false,        {}}
            };
            const auto echoedRecords         = co_await ui.jsFunctionSender<vector<Record>>("webfrontTests.recordsEcho")(records);
            const auto none                  = co_await ui.jsFunctionSender<vector<string>>("webfrontTests.listEcho")(vector<string>{});
            bool       heterogeneousRejected = false;
            try {
                co_await ui.jsFunctionSender<vector<string>>("webfrontTests.heterogeneousList")();
            } catch (const runtime_error&) {
                heterogeneousRejected = true;
            }
            passed = echoed == names && echoedRecords == records && none.empty() && heterogeneousRejected;
        } catch (const exception& error) {
            log::error("List checks failed: {}", error.what());
        }
        ui.jsFunction("webfrontTests.listChecksFinished")(passed);
    }

    void registerBitsetCallbacks() {
        webFront->cppFunction("bitsetEcho", [](const bitset<9>& value) {
            return value;
        });
        webFront->cppFunction("bitsetEmpty", [](bitset<0> value) {
            return value;
        });
        webFront->cppFunction("bitsetGrid", [](const bitset<1024>& value) {
            return value;
        });
        webFront->cppFunction("bitsetTuple", [](tuple<bitset<9>, int> value) {
            return value;
        });
    }

    struct DocumentReadNotice {
        bool& cancelled;
        bool  pending{true};
        ~DocumentReadNotice() {
            if (pending)
                cancelled = true;
        }
    };
    Task readDocument(TestWF::UI ui) {
        documentCancelled[ui.id()] = false;
        DocumentReadNotice notice{documentCancelled[ui.id()]};
        try {
            // Keep initializer-list temporaries out of the co_await expression (GCC coroutine ICE).
            std::vector<dom::ReadRequest> requests;
            requests.push_back({documentTexts.at(ui.id()), dom::Read::text});
            requests.push_back({documentInputs.at(ui.id()), dom::Read::value});
            auto sender = ui.document().read(std::move(requests));
            auto values = co_await std::move(sender);
            ui.jsFunction("documentReadResult")(values.at(0) + "|" + values.at(1));
            state.domDocumentObserved = true;
            notice.pending            = false;
        } catch (...) {
            notice.pending = false;
            throw;
        }
    }

    // Each awaited keydown completes one wait; the third ends only by cancellation, which must remove its listener.
    Task awaitDocument(TestWF::UI ui) {
        awaitCancelled[ui.id()] = false;
        DocumentReadNotice notice{awaitCancelled[ui.id()]};
        try {
            const auto              input = documentInputs.at(ui.id());
            const dom::EventOptions prevent{.preventDefault = true, .stopPropagation = false};
            for (int step = 0; step < 2; ++step) {
                auto sender = input.next("keydown", prevent);
                auto key    = co_await std::move(sender);
                ui.jsFunction("documentAwaitResult")(key);
            }
            state.domAwaitObserved = true;
            auto cancelled         = input.next("keydown", prevent);
            co_await std::move(cancelled);
            ui.jsFunction("documentAwaitResult")("resumed after cancellation");
            notice.pending = false;
        } catch (...) {
            notice.pending = false;
            throw;
        }
    }

    /// A 20 second video without audio, served by ranges (#455); playback needs no runner audio device.
    void registerMediaRoute(TestWF& app) {
        mediaFile = filesystem::temp_directory_path() / ("webfront-range-" + to_string(random_device{}()) + ".webm");
        filesystem::copy_file(WEBFRONT_TEST_MEDIA_FILE, mediaFile);
        mediaRoute = app.addRoute("/webfront/services/test-media/", [this](const http::RouteRequest& request) {
            {
                lock_guard lock(mediaMutex);
                mediaRanges.push_back(request.request.getHeaderValue("Range").value_or("-"));
            }
            fs::File file{ifstream(mediaFile, ios::binary)};
            file.setEntityTag("\"test-media-1\"");  // the content is written once, so its version never changes
            auto reply = http::fileReply(request.request, std::move(file), "video/webm");
            reply.headers.emplace_back("Cache-Control", "no-store");
            return reply;
        });
        webFront->cppFunction("mediaRanges", [this]() {
            lock_guard lock(mediaMutex);
            string     joined;
            for (const auto& range : mediaRanges)
                joined += range + "\n";
            return joined;
        });
    }

    /// Read grants bound to the browser client (#469): hostile active content is served by a bound route.
    void registerReadRoute(TestWF& app) {
        readRoute = app.addReadRoute("/webfront/services/test-read/", [](const http::RouteRequest&, const ReadGrant& grant) {
            const string_view marker = "try { window.top.__readExecuted = true; parent.__readExecuted = true; } catch (e) {} "
                                       "fetch('/webfront/services/test-read/executed').catch(() => {});";
            string            type, body;
            if (grant.rest == "hello.txt") {
                type = "text/plain";
                body = "hello";
            } else if (grant.rest == "evil.html") {
                type = "text/html";
                body = "<script>" + string(marker) + "</script>";
            } else if (grant.rest == "evil.svg") {
                type = "image/svg+xml";
                body = "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4'><script>" + string(marker)
                       + "</script><rect width='4' height='4' fill='red'/></svg>";
            } else if (grant.rest == "legacy.js") {
                type = "text/javascript1.5";
                body = string(marker);
            } else if (grant.rest == "legacy-ecma.js") {
                type = "application/x-ecmascript";
                body = string(marker);
            } else {
                http::RouteReply reply;
                reply.status        = http::Response::notFound;
                reply.contentLength = 0;
                return reply;
            }
            http::RouteReply reply;
            reply.headers.emplace_back("Content-Type", type);
            reply.contentLength = body.size();
            reply.body          = [body = std::move(body), position = size_t{0}](span<char> out) mutable {
                const auto count = min(out.size(), body.size() - position);
                copy_n(body.data() + position, count, out.data());
                position += count;
                return count;
            };
            return reply;
        });
        webFront->cppFunction("readUrl", [this](TestWF::UI ui, string name) {
            return ui.grantRead(readRoute, name);
        });
    }

    void registerCallbacks() {
        closedDomSubscription = webFront->subscribeUIClosed([this](TestWF::UI ui) {
            try {
                static_cast<void>(ui.document());
                closedDocumentRejected[ui.id()] = false;
            } catch (const ConnectionError&) {
                closedDocumentRejected[ui.id()] = true;
            }
        });
        webFront->cppFunction("domClosedDocumentRejected", [this](uint32_t id) {
            return closedDocumentRejected[static_cast<WebLinkId>(id)];
        });
        webFront->cppFunction("reactBurst", [this](TestWF::UI ui) {
            auto [it, inserted] = reactStores.try_emplace(ui.id(), ui, "counter");
            for (std::uint32_t i = 0; i < 1000; ++i)
                it->second.set({i, "été 🌍"});
            return static_cast<std::uint32_t>(ui.id());
        });
        webFront->cppFunction("reactStoreValid", [this](std::uint32_t id) {
            return reactStores.at(static_cast<WebLinkId>(id)).valid();
        });
        webFront->cppFunction("reactPanel", [this](TestWF::UI ui) {
            auto doc   = ui.document();
            auto label = doc.text("C++ island");
            doc.island("panel").append(label);
            doc.flush();
            documentTexts[ui.id()] = label;
            return static_cast<std::uint32_t>(ui.id());
        });
        webFront->cppFunction("domDocumentOffThread", [](TestWF::UI ui) {
            bool               rejected = false;
            std::exception_ptr failure;
            std::thread        caller([&] {
                try {
                    static_cast<void>(ui.document());
                } catch (const std::logic_error&) {
                    rejected = true;
                } catch (...) {
                    failure = std::current_exception();
                }
            });
            caller.join();
            if (failure)
                std::rethrow_exception(failure);
            return rejected;
        });
        webFront->cppFunction("domDocumentBuild", [this](TestWF::UI ui) {
            auto doc   = ui.document();
            auto root  = doc.island();
            auto text  = doc.text("C++ été 🌍");
            auto input = doc.element("input");
            input.property("value", "initial");
            input.listen("input",
                         [text](std::string value) {
                             text.setText(std::move(value));
                         },
                         {true, true});
            root.append(text);
            root.append(input);
            documentTexts[ui.id()]  = text;
            documentInputs[ui.id()] = input;
            return static_cast<uint32_t>(ui.id());
        });
        webFront->cppFunction("formsBuild", [this](TestWF::UI ui) {
            auto doc    = ui.document();
            auto root   = doc.island();
            auto object = std::make_shared<forms_fixture::Settings>();
            auto form   = forms::form(doc, root, object, forms_fixture::settingsDescription());
            auto table  = forms::inspector(doc, root, object, forms_fixture::settingsDescription());
            formsFixtures.erase(ui.id());
            formsFixtures.emplace(ui.id(), FormsFixture{object, form, table});
        });
        // The members that the browser's events wrote, as the description formats them.
        webFront->cppFunction("formsState", [this](TestWF::UI ui) {
            const auto& object = *formsFixtures.at(ui.id()).object;
            string      result;
            for (const auto& field : forms_fixture::settingsDescription().fields)
                result += (result.empty() ? "" : ";") + field.name + "=" + field.read(object);
            return result;
        });
        // C++ changes the object, then refreshes the form and the inspector.
        webFront->cppFunction("formsChange", [this](TestWF::UI ui) {
            auto& fixture           = formsFixtures.at(ui.id());
            fixture.object->speed   = 9;
            fixture.object->density = 0.5;
            fixture.object->wrap    = true;
            fixture.object->pattern = forms_fixture::Pattern::pulsar;
            fixture.object->title   = "From C++";
            fixture.form.refresh();
            fixture.inspector.refresh();
            state.formsObserved = true;
        });
        webFront->cppFunction("domDocumentRead", [this](TestWF::UI ui) {
            documentReads.insert_or_assign(ui.id(), ui.spawn(readDocument(ui)));
        });
        webFront->cppFunction("domDocumentCancelRead", [this](TestWF::UI ui) {
            documentReads.at(ui.id()).requestStop();
        });
        webFront->cppFunction("domDocumentCancelled", [this](TestWF::UI ui) {
            return documentCancelled[ui.id()];
        });
        webFront->cppFunction("domDocumentAwait", [this](TestWF::UI ui) {
            documentAwaits.insert_or_assign(ui.id(), ui.spawn(awaitDocument(ui)));
        });
        webFront->cppFunction("domDocumentCancelAwait", [this](TestWF::UI ui) {
            // The first flush sends the subscription alone, so the unsubscription of the stop travels in a later batch:
            // the browser applies both, in order, before this call resolves.
            ui.document().flush();
            documentAwaits.at(ui.id()).requestStop();
            ui.document().flush();
        });
        webFront->cppFunction("domDocumentAwaitCancelled", [this](TestWF::UI ui) {
            return awaitCancelled[ui.id()];
        });
        webFront->cppFunction("domDocumentNodeValid", [this](uint32_t id) {
            return documentTexts.at(static_cast<WebLinkId>(id)).valid();
        });
        webFront->cppFunction("sendDomBatch", [this](TestWF::UI ui, const vector<uint8_t>& bytes) {
            // A dormant document wrapper must not intercept the low-level event/rejection callbacks below.
            static_cast<void>(ui.document());
            const auto [id, operations] = msg::DomBatch::decode(std::as_bytes(std::span(bytes)));
            msg::DomBatch batch(id);
            for (const auto& operation : operations)
                batch.add(operation);
            ui.sendDomBatch(batch);
            state.domBatchSent = true;
        });
        webFront->cppFunction("wfDom.rejected", [this](uint32_t id, const string& reason) {
            domRejections[id]          = reason;
            state.domRejectionObserved = true;
        });
        webFront->cppFunction("domBatchRejection", [this](uint32_t id) {
            const auto found = domRejections.find(id);
            return found == domRejections.end() ? string{} : found->second;
        });

        webFront->cppFunction("wfDom.event", [this](uint32_t node, uint32_t event, const string& value) {
            using Event = tuple<uint32_t, uint32_t, string_view>;
            static constexpr array<Event, 5> expected{
                Event{10, 4,  "hello"},
                Event{11, 5,   "true"},
                Event{11, 5,  "false"},
                Event{10, 6, "Escape"},
                Event{10, 7,       ""}
            };
            size_t index = 0;
            while (index < expected.size() && expected[index] != Event{node, event, value})
                ++index;
            ++domEventCounts.at(index);  // Last slot counts all unexpected identities or values.
        });
        webFront->cppFunction("domEventCounts", [this] {
            if (domEventCounts == array<uint32_t, 6>{1, 1, 1, 1, 1, 0})
                state.domEventsObserved = true;
            return domEventCounts;
        });

        webFront->cppFunction("cancelBrowserSender", [this] {
            if (cancelledTask)
                cancelledTask->requestStop();
        });
        webFront->cppFunction("senderCancellationObserved", [this] {
            return state.senderCancellationObserved.load();
        });
        webFront->cppFunction("plusPageUrl", [this] {
            const auto origin = webfront::detail::applicationOrigin("127.0.0.1", webFront->port(), networking::secureTransport<TestNet>);
            return frontend::detail::applicationUrl("127.0.0.1", webFront->port(), "a+b.html", origin);
        });
        webFront->cppFunction<string>("rejectedWebSocketUrl", [this] {
            return rejectedWebSocket->url();
        });
        uiSubscription = webFront->subscribeUIStarted([this](TestWF::UI) {
            state.subscriberNotified = true;
        });
        // From another thread, which the callback joins: a broadcast does not wait for the server thread (#401).
        webFront->cppFunction("broadcastFromThread", [this](const string& token) {
            auto        onState = webFront->broadcast("webfrontTests.receiveBroadcast", {.maxPendingWrites = 1});
            std::thread caller([&] {
                onState(token, 401);
            });
            caller.join();
        });
        webFront->cppFunction("callBackCaller", [](TestWF::UI caller, const string& token) {
            caller.jsFunction("webfrontTests.receiveFromCaller")(token);
            return "cpp-result:" + token;
        });
        // Calls a JavaScript function of the page that asks: the state of the bridge tells it (#684).
        webFront->cppFunction("callBridgeStateSpecs", [](TestWF::UI caller, const string& token) {
            caller.jsFunction("bridgeStateSpecs.called")(token);
            return "called:" + token;
        });
        webFront->cppFunction("browserReady", [this](TestWF::UI ui) {
            // Raw origin probes create extra sessions; bind calls to the document reporting ready.
            connectedUI = ui;
            browserReady();
        });
        webFront->cppFunction("recordFromJs", [this](const string& token) {
            state.jsToCppObserved = token == jsToCppToken;
        });
        webFront->cppFunction("recordExtendedFrameFromJs", [this](const string& value) {
            state.jsExtendedFrameObserved = value == string(126, 'x');
        });
        webFront->cppFunction("specsFinished", [this] {
            specsFinished();
        });
        webFront->cppFunction<string, string>("returnFromCpp", [](const string& value) {
            return "cpp-result:" + value;
        });
        webFront->cppFunction<void>("throwFromCpp", [] {
            throw runtime_error("C++ callback failed");
        });
        webFront->cppFunction<void>("throwCodedFromCpp", [] {
            throw BridgeError("denied", "the user said no");
        });
        webFront->cppFunction<string, size_t>("longStringFromCpp", [](size_t size) {
            return string(size, 'x');
        });
        webFront->cppFunction<string, string>("echoString", [](const string& value) {
            return value;
        });
        webFront->cppFunction("integerInCpp", [](int value) {
            return value;
        });
        webFront->cppFunction<size_t, string>("lengthInCpp", [](const string& value) {
            return value.size();
        });
        // Ten typed arrays as ten top-level parameters, the signature deduced from the lambda.
        webFront->cppFunction("recordArraysFromJs",
                              [this](const vector<uint8_t>&  u8,
                                     const vector<int8_t>&   i8,
                                     const vector<uint16_t>& u16,
                                     const vector<int16_t>&  i16,
                                     const vector<uint32_t>& u32,
                                     const vector<int32_t>&  i32,
                                     const vector<uint64_t>& u64,
                                     const vector<int64_t>&  i64,
                                     const vector<float>&    floats,
                                     const vector<double>&   doubles) {
                                  recordArraysFromJs(u8, i8, u16, i16, u32, i32, u64, i64, floats, doubles);
                              });
        webFront->cppFunction("recordTupleFromJs", [this](const tuple<int, string>& value) {
            state.jsTupleObserved = value == tuple<int, string>{42, "tuple"};
        });
    }

    /// The JS side echoes back the very arrays browserReady() sent it, so the cpp* members double as the
    /// expected values and there is a single place to edit when the fixtures change.
    template <typename T, size_t N>
    static bool matches(const vector<T>& actual, const array<T, N>& expected) {
        return equal(actual.begin(), actual.end(), expected.begin(), expected.end());
    }

    /// Compares two same-arity tuples of references element-wise.
    template <typename Actual, typename Expected>
    static bool matchesAll(const Actual& actual, const Expected& expected) {
        static_assert(tuple_size_v<Actual> == tuple_size_v<Expected>, "Echoed arrays and fixtures must correspond");
        return [&]<size_t... I>(index_sequence<I...>) {
            return (matches(get<I>(actual), get<I>(expected)) && ...);
        }(make_index_sequence<tuple_size_v<Actual>>{});
    }

    /// Arity follows the bridge signature under test: ten typed arrays as ten top-level parameters.
    template <typename... Arrays>
    void recordArraysFromJs(const Arrays&... arrays) {
        state.jsArraysObserved = matchesAll(tie(arrays...), tie(cppU8, cppI8, cppU16, cppI16, cppU32, cppI32, cppU64, cppI64, cppFloat, cppDouble));
    }

    void browserReady() {
        state.browserReady = true;
        webFront->spawn(checkSenderResults(requireUI()));
        startBitsetFutureChecks(requireUI());
        webFront->spawn(checkBitsetResults(requireUI()));
        webFront->spawn(checkLists(requireUI()));
        webFront->spawn(checkContainers(requireUI()));
        webFront->spawn(checkErrorCodes(requireUI()));
        cancelledTask = requireUI().spawn(awaitCancelledSender(requireUI()));
        requireUI().jsFunction("webfrontTests.receiveFromCpp")(cppToJsToken);
        requireUI().jsFunction("webfrontTests.receiveArraysFromCpp")(cppU8, cppI8, cppU16, cppI16, cppU32, cppI32, cppU64, cppI64, cppFloat, cppDouble);
        cppResult = requireUI().template jsFunction<string>("webfrontTests.returnToCpp")("from-cpp");
    }

    bool cppResultMatches() {
        if (!cppResult.valid())
            return false;
        try {
            if (cppResult.wait_for(cppResultWaitTimeout) != future_status::ready) {
                log::error("C++ result call timed out after {} seconds", cppResultWaitTimeout.count());
                return false;
            }
            return cppResult.get() == "js-result:from-cpp";
        } catch (const exception& error) {
            log::error("C++ result call failed: {}", error.what());
            return false;
        }
    }

    /// The last spec: everything the specs sent over this connection has been handled.
    void specsFinished() {
        state.hostLoopStoppedByPage = state.hostLoopEnded.load();
        joinHostLoop();
        shutdownDocument.emplace(connectedUI->document());
        shutdownNode            = shutdownDocument->text("pending at shutdown");
        state.cppResultObserved = cppResultMatches();
        state.specsFinished     = true;
    }

    bool cppCallsObserved() const {
        return state.cppResultObserved && state.senderResultsObserved && state.senderCancellationObserved;
    }

    bool browserCallsObserved() const {
        return state.jsToCppObserved && state.jsExtendedFrameObserved && state.jsArraysObserved && state.jsTupleObserved;
    }

    TestWF::UI& requireUI() {
        if (!connectedUI)
            throw runtime_error("Browser callback received without a connected UI");
        return *connectedUI;
    }

    int result() const {
        if (!state.specsFinished) {
            log::error("The specs did not report the end of the run");
            return 1;
        }
        if (!(state.domDocumentObserved && state.domAwaitObserved && state.domBatchSent && state.domRejectionObserved && state.domEventsObserved
              && state.formsObserved && state.browserReady && state.subscriberNotified && state.hostLoopStoppedByPage && browserCallsObserved()
              && cppCallsObserved() && rejectedWebSocket->rejectedRequests() >= 2)) {
            log::error("The specs passed but one of the bridge-direction checks failed");
            return 1;
        }

        log::info("Automated Jasmine browser integration test passed");
        return 0;
    }
};

}  // namespace

int main(int argc, char** argv) {
    log::setLogLevel(log::Warn);
    const auto consoleSink = log::addSinks(log::clogSink);

#ifdef WEBFRONT_TEST_TLS_FIXTURE
    // CEF reads its switches from the process command line. Pass only wf options to the driver.
    vector<char*> driverArgs{argv[0]};
    for (int i = 1; i < argc; ++i) {
        const string_view option(argv[i]);
        if (!option.starts_with("--ignore-certificate-errors-spki-list=") && !option.starts_with("--user-data-dir=") && option != "--disable-frame-rate-limit")
            driverArgs.push_back(argv[i]);
    }
    argc = static_cast<int>(driverArgs.size());
    argv = driverArgs.data();
#endif
    BrowserIntegrationTest test;
    const int              result = webfront::testdriver::main<WEBFRONT_TEST_FRONTEND>(argc, argv, "webtest", test);
    log::removeSinks(consoleSink);
    return result;
}
