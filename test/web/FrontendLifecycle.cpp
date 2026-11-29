// SPDX-License-Identifier: Apache-2.0 OR CECILL-B
// Author: Ambroise Leclerc
// Created: 2026-10-18
//
// WebFront — tests/web
// Role: Lifecycle test shared by the real frontends: start, show, close, restart and failure stages with a watchdog.
// Thread: ui-loop | Alloc: unrestricted
// LLM: real-browser test; a stage is selected through the bridge by the specs

#include "../driver/TestFrontend.hpp"
#include <webfront/system/NativeFS.hpp>
#include <webfront/UIThread.hpp>
#include <webfront/utils/Json.hpp>
#include <webfront/WebFront.hpp>

#include <atomic>
#include <chrono>
#include <concepts>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef WEBFRONT_TEST_FRONTEND
    #error WEBFRONT_TEST_FRONTEND must select an embedded frontend
#endif

namespace {
// Counts the files the server was asked for and serves none of them: a window that did not connect tells whether its page
// was requested at all (#716).
class RequestLog {
    static inline std::mutex                      mutex;
    static inline std::map<std::string, unsigned> requests;

public:
    explicit RequestLog(const std::filesystem::path&) { }
    std::optional<webfront::fs::File> open(const std::filesystem::path& file) {
        std::lock_guard lock{mutex};
        ++requests[file.filename().generic_string()];
        return std::nullopt;
    }
    static unsigned count(const std::string& file) {
        std::lock_guard lock{mutex};
        const auto      found = requests.find(file);
        return found == requests.end() ? 0 : found->second;
    }
};

using Frontend = WEBFRONT_TEST_FRONTEND;
using TestFS   = webfront::fs::Multi<RequestLog, webfront::fs::IndexFS, webfront::fs::NativeDebugFS>;
using App      = webfront::BasicWFWithFrontend<webfront::NetProvider, TestFS, webfront::testdriver::TestFrontend<Frontend>>;
static_assert(Frontend::action == webfront::frontend::Action::closeServerAfterOpen);

// Values reported by the lifecycle pages; keep their named constants in sync with this enum.
enum class LifecycleStage : std::int32_t {
    uninstrumented          = 0,
    bridgeConnected         = 1,
    associationOrigins      = 2,
    associationSecondSocket = 3,
    associationRegistration = 4,
    policyPopup             = 5,
    policyNavigation        = 6,
    policyDestination       = 7,
    pageCompleted           = 8,
    windowClosed            = 9,
    startingInstrumented    = 10,
};
std::atomic<LifecycleStage> lifecycleStage = LifecycleStage::uninstrumented;
constexpr const char*       stageName(LifecycleStage stage) {
    switch (stage) {
        case LifecycleStage::uninstrumented:
            return "uninstrumented mode or frontend initialization";
        case LifecycleStage::bridgeConnected:
            return "bridge connected";
        case LifecycleStage::associationOrigins:
            return "association: checking origins";
        case LifecycleStage::associationSecondSocket:
            return "association: waiting for second WebSocket";
        case LifecycleStage::associationRegistration:
            return "association: waiting for second connection registration";
        case LifecycleStage::policyPopup:
            return "policy: bridge ready, opening popup";
        case LifecycleStage::policyNavigation:
            return "policy: waiting for navigation or cancellation";
        case LifecycleStage::policyDestination:
            return "policy: destination bridge ready";
        case LifecycleStage::pageCompleted:
            return "page reported completion, waiting for window close";
        case LifecycleStage::windowClosed:
            return "window closed, checking results or shutting down";
        case LifecycleStage::startingInstrumented:
            return "starting frontend or waiting for first bridge connection";
    }
    return "unknown stage";
}

// A stuck UI loop or a page which never settles must fail before CTest's outer timeout. The watchdog
// terminates the process because the owning thread cannot safely be unwound; EXIT_FAILURE makes CTest fail.
class LifecycleWatchdog {
    std::mutex              mutex;
    std::condition_variable changed;
    bool                    finished = false;
    std::thread             worker;

public:
    explicit LifecycleWatchdog(std::chrono::seconds timeout)
        : worker([this, timeout] {
              std::unique_lock lock{mutex};
              if (!changed.wait_for(lock, timeout, [this] {
                      return finished;
                  })) {
                  std::cerr << "Lifecycle timeout at stage: " << stageName(lifecycleStage.load()) << std::endl;
                  std::_Exit(EXIT_FAILURE);
              }
          }) { }
    ~LifecycleWatchdog() {
        {
            std::lock_guard lock{mutex};
            finished = true;
        }
        changed.notify_one();
        worker.join();
    }
};

template <class Application>
void registerLifecycleStage(Application& app) {
    app.cppFunction("lifecycleStage", [](std::int32_t stage) {
        if (stage >= static_cast<std::int32_t>(LifecycleStage::associationOrigins) && stage <= static_cast<std::int32_t>(LifecycleStage::pageCompleted))
            lifecycleStage = static_cast<LifecycleStage>(stage);
    });
}

int show(std::string_view page) {
    App               app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
    std::atomic<bool> connected = false;
    app.onUIStarted([&](App::UI) {
        connected = true;
    });
    app.show(page);
    if (connected)
        throw std::runtime_error("Unexpected bridge connection");
    return 0;
}

// The page of the view is associated with the view of the frontend; a second connection from the same page, without the
// secret, is not (ADR-020, rule 3).
int checkViewAssociation() {
    App               app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
    std::mutex        mutex;
    std::vector<bool> embedded;
    std::vector<bool> local;
    std::atomic<bool> originsChecked = false;
    lifecycleStage                   = LifecycleStage::startingInstrumented;
    registerLifecycleStage(app);
    app.onUIStarted([&](App::UI ui) {
        std::scoped_lock lock{mutex};
        if (embedded.empty())
            lifecycleStage = LifecycleStage::bridgeConnected;
        embedded.push_back(ui.isEmbeddedView());
        local.push_back(ui.isLocalClient());
    });
    app.cppFunction("startedConnections", [&] {
        std::scoped_lock lock{mutex};
        return static_cast<std::uint32_t>(embedded.size());
    });
    app.cppFunction("associationScript", [](std::string address) {
        return webfront::detail::viewSecretScript(std::string(64, 'a'), webfront::detail::browserOrigin(address, "9002"));
    });
    app.cppFunction("originsChecked", [&] {
        originsChecked = true;
    });
    app.show("view-association.html");
    lifecycleStage = LifecycleStage::windowClosed;
    if (!originsChecked)
        throw std::runtime_error("The view association script did not match the browser's serialized IPv6 origins");
    std::scoped_lock lock{mutex};
    if (embedded.size() != 2)
        throw std::runtime_error("Expected two bridge connections");
    if (!embedded[0] || !local[0])
        throw std::runtime_error("The page of the view is not associated with the view");
    if (embedded[1] || local[1])
        throw std::runtime_error("A connection without the secret was associated with the view");
    return 0;
}

// Exercise a page stage report through the real bridge without making the other scenarios depend on telemetry.
int checkStageReport() {
    App app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
    registerLifecycleStage(app);
    std::atomic<bool> observed = false;
    app.cppFunction("stageProbeFinished", [&] {
        observed = lifecycleStage == LifecycleStage::associationOrigins;
    });
    app.show("lifecycle-stage-probe.html");
    if (!observed)
        throw std::runtime_error("The page stage report did not reach the lifecycle runner");
    return 0;
}

// What the interface thread's executor reports for one operation.
enum class Outcome { ran, stopped, unavailable, failed };

struct OutcomeReceiver {
    using receiver_concept = webfront::networking::ex::receiver_tag;
    std::promise<std::pair<Outcome, bool>>* result;  // the Outcome, and whether it completed on the interface thread
    webfront::frontend::UIExecutor          executor;
    auto                                    get_env() const noexcept {
        return webfront::networking::ex::prop{webfront::networking::ex::get_stop_token, webfront::networking::ex::never_stop_token{}};
    }
    void set_value() && noexcept {
        result->set_value({Outcome::ran, executor.onUIThread()});
    }
    void set_stopped() && noexcept {
        result->set_value({Outcome::stopped, false});
    }
    void set_error(std::exception_ptr error) && noexcept {
        try {
            std::rethrow_exception(error);
        } catch (const webfront::frontend::UIExecutorUnavailable&) {
            result->set_value({Outcome::unavailable, false});
        } catch (...) {
            result->set_value({Outcome::failed, false});
        }
    }
};

struct ScheduledOperation {
    std::promise<std::pair<Outcome, bool>>                                       result;
    decltype(webfront::networking::ex::connect(std::declval<decltype(std::declval<webfront::frontend::UIExecutor>().schedule())>(),
                                               std::declval<OutcomeReceiver>())) operation;
    explicit ScheduledOperation(const webfront::frontend::UIExecutor& executor)
        : operation(webfront::networking::ex::connect(executor.schedule(), OutcomeReceiver{&result, executor})) { }
    std::future<std::pair<Outcome, bool>> start() {
        auto future = result.get_future();
        webfront::networking::ex::start(operation);
        return future;
    }
};

// The window's interface thread runs the operations, and closing the window completes the pending ones stopped: every
// operation completes exactly once, none runs on another thread or after closure, and the executor is unavailable afterwards.
int checkUIExecutor() {
    App        app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
    const auto executor   = app.uiExecutor();
    const auto mainThread = std::this_thread::get_id();
    if (executor.available())
        throw std::runtime_error("The executor is available before the window opens");
    std::atomic<int>  ran   = 0;
    std::atomic<bool> error = false;
    std::string       message;
    std::jthread      client([&] {
        try {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!executor.available()) {
                if (std::chrono::steady_clock::now() > deadline)
                    throw std::runtime_error("The executor never became available");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            std::list<ScheduledOperation>                      operations;
            std::vector<std::future<std::pair<Outcome, bool>>> results;
            while (executor.available() && results.size() < 5000) {
                operations.emplace_back(executor);
                results.push_back(operations.back().start());
                if (results.size() % 16 == 0)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            for (auto& future : results) {
                if (future.wait_for(std::chrono::seconds(30)) != std::future_status::ready)
                    throw std::runtime_error("An operation never completed");
                const auto [outcome, onInterfaceThread] = future.get();
                if (outcome == Outcome::ran) {
                    ++ran;
                    if (!onInterfaceThread)
                        throw std::runtime_error("An operation ran away from the interface thread");
                } else if (outcome == Outcome::failed) {
                    throw std::runtime_error("An operation failed");
                }
            }
        } catch (const std::exception& e) {
            message = e.what();
            error   = true;
        }
    });
    app.show("no-bridge.html");
    client.join();
    if (error)
        throw std::runtime_error(message);
    if (ran == 0)
        throw std::runtime_error("No operation ran on the interface thread");
    if (executor.available() || executor.onUIThread())
        throw std::runtime_error("The executor is still available after the window closed");
    ScheduledOperation late(executor);
    auto               future = late.start();
    if (future.get().first != Outcome::unavailable)
        throw std::runtime_error("An operation scheduled after closure was not refused");
    (void)mainThread;
    return 0;
}

// Reads the native window on the interface thread, from an operation of the executor.
struct WindowReader {
    using receiver_concept = webfront::networking::ex::receiver_tag;
    std::promise<webfront::frontend::NativeWindowResult>* result;
    webfront::frontend::NativeWindow                      window;
    auto                                                  get_env() const noexcept {
        return webfront::networking::ex::prop{webfront::networking::ex::get_stop_token, webfront::networking::ex::never_stop_token{}};
    }
    void set_value() && noexcept {
        result->set_value(window.get());
    }
    void set_stopped() && noexcept {
        result->set_value(std::unexpected(webfront::frontend::NativeWindowError::closed));
    }
    void set_error(std::exception_ptr) && noexcept {
        result->set_value(std::unexpected(webfront::frontend::NativeWindowError::unsupported));
    }
};

// The native window of the frontend: absent before open, refused to other threads, given on the interface thread while the
// window lives, and gone once it closed.
int checkNativeWindow() {
    using webfront::frontend::NativeWindowError;
    App        app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
    const auto window   = app.nativeWindow();
    const auto executor = app.uiExecutor();
    if (window.get().error_or(NativeWindowError::closed) != NativeWindowError::notOpen)
        throw std::runtime_error("The window is given (or has a wrong error) before the window opens");
    std::atomic<bool> error = false;
    std::string       message;
    std::jthread      client([&] {
        try {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            // CEF can publish the window (OnAfterCreated) while it creates it, before open() attaches the executor: wait for both,
            // or the read scheduled below could find no loop.
            while (window.get().error_or(NativeWindowError::closed) == NativeWindowError::notOpen || !executor.available()) {
                if (std::chrono::steady_clock::now() > deadline)
                    throw std::runtime_error("The window was never published, or the executor never became available");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (window.get().error_or(NativeWindowError::notOpen) != NativeWindowError::wrongThread)
                throw std::runtime_error("The window was given to a thread that is not the interface thread");
            std::promise<webfront::frontend::NativeWindowResult> answer;
            auto operation = webfront::networking::ex::connect(executor.schedule(), WindowReader{&answer, window});
            auto future    = answer.get_future();
            webfront::networking::ex::start(operation);
            if (future.wait_for(std::chrono::seconds(30)) != std::future_status::ready)
                throw std::runtime_error("The read on the interface thread never completed");
            const auto read = future.get();
            if (!read)
                throw std::runtime_error("The window was not given on the interface thread");
            if (!read->pointer)
                throw std::runtime_error("The native window is a null pointer");
        } catch (const std::exception& e) {
            message = e.what();
            error   = true;
        }
    });
    app.show("no-bridge.html");
    client.join();
    if (error)
        throw std::runtime_error(message);
    if (window.get().error_or(NativeWindowError::notOpen) != NativeWindowError::closed)
        throw std::runtime_error("The window is still given after the window closed");
    return 0;
}

// What a second open() attempted from the interface thread, during the first, did and left behind.
struct SecondOpenOutcome {
    bool refused        = false;  // the second open() threw
    bool sameWindow     = false;  // the published window is still the first one
    bool executorStill  = false;  // the executor is still attached
    bool windowReadable = false;
};

struct SecondOpener {
    using receiver_concept = webfront::networking::ex::receiver_tag;
    std::promise<SecondOpenOutcome>* result;
    webfront::frontend::NativeWindow window;
    webfront::frontend::UIExecutor   executor;
    void*                            firstWindow;
    auto                             get_env() const noexcept {
        return webfront::networking::ex::prop{webfront::networking::ex::get_stop_token, webfront::networking::ex::never_stop_token{}};
    }
    void set_value() && noexcept {
        SecondOpenOutcome outcome;
        try {
            webfront::testdriver::TestFrontend<Frontend>::open("0", "no-bridge.html");
        } catch (const std::exception&) {
            outcome.refused = true;
        } catch (...) {
            outcome.refused = true;
        }
        const auto after       = window.get();
        outcome.windowReadable = after.has_value();
        outcome.sameWindow     = after && after->pointer == firstWindow;
        outcome.executorStill  = executor.available() && executor.onUIThread();
        result->set_value(outcome);
    }
    void set_stopped() && noexcept {
        result->set_value({});
    }
    void set_error(std::exception_ptr) && noexcept {
        result->set_value({});
    }
};

// A second open() on the interface thread, while the first runs, is refused before it creates a view: the window published for
// the first application, and its executor, stay the ones its connections and dialogs rely on.
int checkSecondOpen() {
    App               app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
    const auto        window   = app.nativeWindow();
    const auto        executor = app.uiExecutor();
    std::atomic<bool> error    = false;
    std::string       message;
    std::jthread      client([&] {
        try {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (window.get().error_or(webfront::frontend::NativeWindowError::closed) == webfront::frontend::NativeWindowError::notOpen
                   || !executor.available()) {
                if (std::chrono::steady_clock::now() > deadline)
                    throw std::runtime_error("The window was never published, or the executor never became available");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            // The first window's pointer, read on the interface thread like the second open() will read it again.
            std::promise<webfront::frontend::NativeWindowResult> first;
            auto firstOperation = webfront::networking::ex::connect(executor.schedule(), WindowReader{&first, window});
            auto firstFuture    = first.get_future();
            webfront::networking::ex::start(firstOperation);
            if (firstFuture.wait_for(std::chrono::seconds(30)) != std::future_status::ready)
                throw std::runtime_error("The first read on the interface thread never completed");
            const auto initial = firstFuture.get();
            if (!initial)
                throw std::runtime_error("The first window was not given on the interface thread");
            std::promise<SecondOpenOutcome> answer;
            auto operation = webfront::networking::ex::connect(executor.schedule(), SecondOpener{&answer, window, executor, initial->pointer});
            auto future    = answer.get_future();
            webfront::networking::ex::start(operation);
            if (future.wait_for(std::chrono::seconds(30)) != std::future_status::ready)
                throw std::runtime_error("The second open() never completed");
            const auto outcome = future.get();
            if (!outcome.refused)
                throw std::runtime_error("A second open() during the first was not refused");
            if (!outcome.windowReadable || !outcome.sameWindow)
                throw std::runtime_error("The second open() replaced or withdrew the window of the first");
            if (!outcome.executorStill)
                throw std::runtime_error("The second open() detached the executor of the first");
        } catch (const std::exception& e) {
            message = e.what();
            error   = true;
        }
    });
    app.show("no-bridge.html");
    client.join();
    if (error)
        throw std::runtime_error(message);
    return 0;
}

int expectNavigationFailure() {
    try {
        webfront::testdriver::TestFrontend<Frontend>::open("0", "index.html");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 0;  // The contract requires an exception, without prescribing its wording.
    }
    throw std::runtime_error("Failed initial navigation did not throw");
}

// Report the engine's actual cancellation to the surviving document. Chromium does not
// consistently expose embedder cancellation through the JavaScript Navigation API. The frontends that do not name the
// cancelled URL use it; a build with CEF alone does not.
[[maybe_unused]] constexpr auto cancellationScript = "globalThis.dispatchEvent(new Event('webfront-policy-cancelled'))";

#ifdef WEBFRONT_EMBED_CEF
// CEF names the navigation it cancelled: the page counts only the one it started, and reports any other one (#731), such as
// a navigation of the main frame to a page outside the allow-list that the engine starts by itself on a loaded machine.
inline std::string cancellationScriptFor(const std::string& url) {
    return "globalThis.dispatchEvent(new CustomEvent('webfront-policy-cancelled', {detail: " + webfront::json::quote(url) + "}))";
}

class PolicyLifecycleClient : public webfront::cef::SimpleCEFClient {
public:
    using SimpleCEFClient::SimpleCEFClient;
    bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool gesture, bool redirect) override {
        const bool cancelled = SimpleCEFClient::OnBeforeBrowse(browser, frame, request, gesture, redirect);
        if (cancelled && frame->IsMain())
            reportCancellation(frame, request->GetURL().ToString(), redirect ? "a redirect" : "a navigation");
        return cancelled;
    }
    bool OnOpenURLFromTab(CefRefPtr<CefBrowser>         browser,
                          CefRefPtr<CefFrame>           frame,
                          const CefString&              target,
                          cef_window_open_disposition_t disposition,
                          bool                          gesture) override {
        const bool cancelled = SimpleCEFClient::OnOpenURLFromTab(browser, frame, target, disposition, gesture);
        if (cancelled && disposition == CEF_WOD_CURRENT_TAB && frame && frame->IsMain())
            reportCancellation(frame, target.ToString(), "an opening in the current tab");
        return cancelled;
    }

private:
    static void reportCancellation(CefRefPtr<CefFrame> frame, const std::string& url, std::string_view kind) {
        std::cerr << "The content policy cancelled " << kind << " of the main frame to " << url << " (from " << frame->GetURL().ToString() << ")" << std::endl;
        frame->ExecuteJavaScript(cancellationScriptFor(url), frame->GetURL(), 0);
    }
};
#endif

struct PolicyLifecycleFrontend {
    static constexpr auto action = Frontend::action;
    static void           initialize() {
        webfront::detail::ensureFrontendInitialized<Frontend>();
    }
    static void open(std::string_view port, std::string_view page) {
        open("127.0.0.1", port, page, {});
    }
    static void open(std::string_view address, std::string_view port, std::string_view page, const webfront::ContentPolicy& policy) {
#if defined(WEBFRONT_EMBED_WEBKITGTK) && defined(__linux__)
        if constexpr (std::same_as<Frontend, webfront::frontend::WebKitGTKFrontend>) {
            webfront::frontend::detail::webkitgtk::OpenOptions options{.contentPolicy = policy};
            options.configure = [](auto& session) {
                session.navigationCancelled = [&session] {
                    session.evaluate(cancellationScript);
                };
            };
            webfront::frontend::detail::webkitgtk::open(address, port, page, options);
            return;
        }
#endif
#ifdef WEBFRONT_EMBED_CEF
        if constexpr (std::same_as<Frontend, webfront::frontend::CEFFrontend>) {
            webfront::cef::detail::openWindow(webfront::frontend::detail::applicationUrl(address, port, page),
                                              webfront::detail::BoundContentPolicy{webfront::detail::applicationOrigin(address, port), policy},
                                              new PolicyLifecycleClient);
        } else
#endif
#if defined(WEBFRONT_EMBED_WEBVIEW2) && defined(_WIN32)
            if constexpr (std::same_as<Frontend, webfront::frontend::WebView2Frontend>) {
            using namespace webfront::frontend::detail::webview2;
            Apartment apartment;
            auto      session            = std::make_shared<Session>();
            session->contentPolicy       = webfront::detail::BoundContentPolicy{webfront::detail::applicationOrigin(address, port), policy};
            session->url                 = applicationUrl(address, port, page);
            session->navigationCancelled = [weak = std::weak_ptr<Session>(session)] {
                if (auto live = weak.lock())
                    check(live->view->ExecuteScript(utf16(cancellationScript).c_str(), nullptr), "reporting native navigation cancellation");
            };
            session->createWindow(webfront::testdriver::visibleWindows);
            session->start(userDataFolder());
            session->run();
        } else
#endif
#if defined(WEBFRONT_EMBED_WKWEBVIEW) && defined(__APPLE__)
            if constexpr (std::same_as<Frontend, webfront::frontend::WKWebViewFrontend>) {
            using namespace webfront::frontend::detail::wkwebview;
            initialize();
            Object  pool(send(type("NSAutoreleasePool"), "new"));
            Session session(webfront::frontend::detail::applicationUrl(address, port, page),
                            {.contentPolicy = policy, .visible = webfront::testdriver::visibleWindows});
            session.navigationCancelled = [&] {
                Object script(text(cancellationScript));
                send<void>(session.view, "evaluateJavaScript:completionHandler:", script.get(), static_cast<id>(nullptr));
            };
            session.create();
            session.start();
            session.run();
        } else
#endif
        {
            throw std::runtime_error("Content-policy lifecycle probe needs a native cancellation observer for this frontend");
        }
    }
};

int checkContentPolicy(bool allowNavigation) {
    webfront::ContentPolicy policy;
    policy.bridgeAllowedOrigins = {"http://localhost:9002"};
    if (allowNavigation)
        policy.navigationAllowedOrigins = {"http://localhost:9002"};
    using PolicyApp = webfront::BasicWFWithFrontend<webfront::NetProvider, TestFS, PolicyLifecycleFrontend>;
    PolicyApp app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path(), .contentPolicy = policy});
    lifecycleStage = LifecycleStage::startingInstrumented;
    registerLifecycleStage(app);
    app.onUIStarted([](PolicyApp::UI) {
        auto initial = LifecycleStage::startingInstrumented;
        lifecycleStage.compare_exchange_strong(initial, LifecycleStage::bridgeConnected);
    });
    std::atomic<bool> completed = false;
    std::atomic<bool> escaped   = false;
    std::atomic<bool> navigated = false;
    app.cppFunction("policyCompleted", [&] {
        lifecycleStage = LifecycleStage::pageCompleted;
        completed      = true;
    });
    app.cppFunction("policyEscaped", [&] {
        lifecycleStage = LifecycleStage::pageCompleted;
        escaped        = true;
    });
    app.cppFunction("policyNavigated", [&] {
        lifecycleStage = LifecycleStage::pageCompleted;
        navigated      = true;
    });
    // A cancellation that the page did not provoke is not the outcome of the case: it is logged, and the page keeps waiting
    // for the navigation it started (#731).
    app.cppFunction("policyOtherCancellation", [](std::string url, std::string target) {
        std::cerr << "The page ignored the cancellation of a navigation to " << url << ", which is not its own to " << target << std::endl;
    });
    app.show("content-policy.html");
    lifecycleStage = LifecycleStage::windowClosed;
    if (escaped)
        throw std::runtime_error("Frontend allowed an unmanaged popup");
    if (completed == allowNavigation)
        throw std::runtime_error("Frontend reported an unexpected navigation cancellation");
    if (navigated != allowNavigation)
        throw std::runtime_error("Frontend did not reach the expected destination");
    return 0;
}

// A host thread that keeps working while show() runs: it talks to the page, then ends the session (#567).
template <typename Application>
class HostSession {
    std::mutex                              mutex;
    std::condition_variable                 changed;
    std::optional<typename Application::UI> page;
    bool                                    abandoned = false;

public:
    /// The session is over: a host still waiting for the page gives up.
    void abandon() {
        {
            std::lock_guard lock{mutex};
            abandoned = true;
        }
        changed.notify_all();
    }
    void setup(Application& app) {
        app.cppFunction("pageReady", [this](typename Application::UI ui) {
            lifecycleStage = LifecycleStage::bridgeConnected;
            {
                std::lock_guard lock{mutex};
                page = ui;
            }
            changed.notify_all();
        });
    }
    /// On the host's thread: waits for the page, then exchanges with it. The watchdog bounds the wait.
    std::string exchange() {
        std::unique_lock lock{mutex};
        changed.wait(lock, [this] {
            return page.has_value() || abandoned;
        });
        if (!page)
            return {};
        auto ui = *page;
        lock.unlock();
        return ui.template jsFunction<std::string>("hostTests.echo")("host").get();
    }
};

// show() keeps the interface thread; the host's own thread exchanges with the page and asks the window to close.
int checkHostClose() {
    App app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
    lifecycleStage = LifecycleStage::startingInstrumented;
    if (app.requestClose())
        throw std::runtime_error("A close request was accepted before any window was open");
    HostSession<App> session;
    session.setup(app);
    std::string       answer;
    std::atomic<bool> accepted = false;
    std::thread       host([&] {
        try {
            answer = session.exchange();
            if (!answer.empty())
                accepted = app.requestClose();  // the page answered: its window is open
        } catch (const std::exception& error) {
            answer = error.what();
        }
    });
    struct Join {
        HostSession<App>& session;
        std::thread&      thread;
        ~Join() {
            session.abandon();
            thread.join();
        }
    };
    {
        Join join{session, host};
        app.show("host-close.html");
        lifecycleStage = LifecycleStage::windowClosed;
    }
    if (answer != "host-from-page")
        throw std::runtime_error("The host thread did not exchange with the page: '" + answer + "'");
    if (!accepted)
        throw std::runtime_error("The close request of the host was not accepted");
    if (app.requestClose())
        throw std::runtime_error("A close request was accepted after the window closed");
    return 0;
}

// A second window of the application (#616): both pages share the C++ functions and the pushed calls of one application;
// closing the second leaves the first usable, closing the first closes the second. A frontend that cannot show a second
// window must refuse the call with an exception instead of opening a browser.
constexpr const char* secondPage = "second-window.html?name=editor";
constexpr const char* earlyPage  = "second-window.html?name=early";

class SecondWindows {
    std::mutex                          mutex;
    std::condition_variable             changed;
    std::map<std::string, App::UI>      windows;
    std::map<std::string, bool>         embedded;
    std::map<std::string, std::int64_t> seen;
    std::int64_t                        counter     = 0;
    unsigned                            connections = 0;
    bool                                abandoned   = false;

    template <typename Predicate>
    bool waitFor(Predicate predicate) {
        std::unique_lock lock{mutex};
        return changed.wait_for(lock,
                                std::chrono::seconds(20),
                                [&] {
                                    return predicate() || abandoned;
                                })
               && !abandoned && predicate();
    }

public:
    void abandon() {
        {
            std::lock_guard lock{mutex};
            abandoned = true;
        }
        changed.notify_all();
    }
    void setup(App& app) {
        app.onUIStarted([this](App::UI) {
            std::lock_guard lock{mutex};
            ++connections;
        });
        app.cppFunction("windowReady", [this](App::UI ui, std::string name) {
            lifecycleStage = LifecycleStage::bridgeConnected;
            {
                std::lock_guard lock{mutex};
                windows.insert_or_assign(name, ui);
                embedded[name] = ui.isEmbeddedView();
            }
            changed.notify_all();
        });
        app.cppFunction("bump", [this] {
            std::vector<App::UI> all;
            std::int64_t         value;
            {
                std::lock_guard lock{mutex};
                value = ++counter;
                for (auto& [name, ui] : windows)
                    all.push_back(ui);
            }
            for (auto& ui : all) {
                try {
                    ui.jsFunction("windowTests.changed")(value);
                } catch (...) {  // a window that closed meanwhile
                }
            }
        });
        app.cppFunction("seen", [this](std::string name, std::int64_t value) {
            {
                std::lock_guard lock{mutex};
                seen[name] = value;
            }
            changed.notify_all();
        });
    }
    bool ready(const std::string& name) {
        return waitFor([&] {
            return windows.contains(name);
        });
    }
    bool isEmbedded(const std::string& name) {
        std::lock_guard lock{mutex};
        return embedded[name];
    }
    unsigned connectionCount() {
        std::lock_guard lock{mutex};
        return connections;
    }
    /// The names of the windows whose page announced itself.
    std::string readyNames() {
        std::lock_guard lock{mutex};
        std::string     names;
        for (const auto& [name, ui] : windows)
            names += (names.empty() ? "" : ", ") + name;
        return names.empty() ? "none" : names;
    }
    App::UI window(const std::string& name) {
        std::lock_guard lock{mutex};
        return windows.at(name);
    }
    void forget(const std::string& name) {
        std::lock_guard lock{mutex};
        windows.erase(name);
    }
    bool saw(const std::string& name, std::int64_t value) {
        return waitFor([&] {
            return seen.contains(name) && seen[name] == value;
        });
    }
};

// Runs `function` on the interface thread once started; the future gives the executor's outcome (ran, stopped, unavailable).
template <typename Function>
class OnInterfaceThread {
    struct Receiver {
        using receiver_concept = webfront::networking::ex::receiver_tag;
        OnInterfaceThread* self;
        auto               get_env() const noexcept {
            return webfront::networking::ex::prop{webfront::networking::ex::get_stop_token, webfront::networking::ex::never_stop_token{}};
        }
        void set_value() && noexcept {
            self->function();
            self->done.set_value(Outcome::ran);
        }
        void set_stopped() && noexcept {
            self->done.set_value(Outcome::stopped);
        }
        void set_error(std::exception_ptr) && noexcept {
            self->done.set_value(Outcome::unavailable);
        }
    };
    Function                                                              function;
    std::promise<Outcome>                                                 done;
    decltype(webfront::networking::ex::connect(std::declval<decltype(std::declval<webfront::frontend::UIExecutor>().schedule())>(),
                                               std::declval<Receiver>())) operation;

public:
    OnInterfaceThread(const webfront::frontend::UIExecutor& executor, Function work)
        : function(std::move(work)), operation(webfront::networking::ex::connect(executor.schedule(), Receiver{this})) { }
    std::future<Outcome> outcome() {
        return done.get_future();
    }
    void start() noexcept {
        webfront::networking::ex::start(operation);
    }
};

// The milestones of each window's start (WEBFRONT_STARTUP_TRACE), on standard error: CTest keeps them with a failure.
void traceStartup() {
#if defined(_WIN32)
    _putenv_s("WEBFRONT_STARTUP_TRACE", "1");  // also sets the process environment block, which WebView2's trace reads
#else
    setenv("WEBFRONT_STARTUP_TRACE", "1", 1);
#endif
}

int checkSecondWindow() {
    traceStartup();
    App app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
    lifecycleStage         = LifecycleStage::startingInstrumented;
    bool refusedBeforeShow = false;
    try {
        app.openSecondaryWindow(secondPage);
    } catch (const std::logic_error&) {
        refusedBeforeShow = true;
    }
    if (!refusedBeforeShow)
        throw std::runtime_error("A second window was accepted before show()");
    if (app.requestClose(secondPage))
        throw std::runtime_error("A close request of a window was accepted before show()");
    SecondWindows windows;
    windows.setup(app);
    std::string       failure;
    std::atomic<bool> earlyOpened = false;
    std::thread       host([&] {
        try {
            const auto check = [&](bool condition, const char* message) {
                if (!condition)
                    throw std::runtime_error(message);
            };
            if constexpr (App::supportsSecondaryWindow) {
                // As soon as the interface loop runs, before the first page connected (WebView2 is still creating its
                // environment then), a second window opens: the call waits for the first one instead of refusing (#646).
                const auto executor = app.uiExecutor();
                for (int attempt = 0; attempt < 2000 && !executor.available(); ++attempt)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                app.openSecondaryWindow(earlyPage);
                earlyOpened = true;
            }
            check(windows.ready("main"), "The first window did not connect");
            if constexpr (!App::supportsSecondaryWindow) {
                bool refused = false;
                try {
                    app.openSecondaryWindow(secondPage);
                } catch (const std::logic_error&) {
                    refused = true;
                }
                check(refused, "A frontend without a second window did not refuse the call");
            } else {
                // What a failure tells apart (#716): a window never opened, a page never requested from the server, a page
                // whose WebSocket never connected, a connection whose page never announced itself.
                if (!windows.ready("early"))
                    throw std::runtime_error(
                        "The window opened as the first one started did not connect (window opened: " + std::string(earlyOpened ? "yes" : "no")
                        + "; requests of second-window.html: " + std::to_string(RequestLog::count("second-window.html")) + " of 2; WebSocket connections: "
                        + std::to_string(windows.connectionCount()) + " of 2; pages announced: " + windows.readyNames() + ")");
                check(app.requestClose(earlyPage), "The close request of the early window was refused");
                for (int attempt = 0; attempt < 200 && app.requestClose(earlyPage); ++attempt)
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                check(!app.requestClose(earlyPage), "The early window did not close");
                windows.forget("early");
                windows.window("main").jsFunction("windowTests.setStorage")(std::string("from-main"));
                // The round trip orders the fire-and-forget write before creating the second view.
                check(windows.window("main").template jsFunction<std::string>("windowTests.getStorage")().get() == "from-main",
                      "The first window could not write storage");
                webfront::WindowOptions options;
                options.title  = "Second window";
                options.width  = 640;
                options.height = 480;
                app.openSecondaryWindow(secondPage, options);
                check(windows.ready("editor"), "The second window did not connect");
                check(windows.isEmbedded("main") && windows.isEmbedded("editor"), "A window of the application lacks the proof of an embedded view");
                check(windows.window("editor").template jsFunction<std::string>("windowTests.getStorage")().get() == "from-main",
                      "The second window does not share storage");
                // The same page again brings the window to the front: no third connection.
                app.openSecondaryWindow(secondPage, options);
                check(windows.window("editor").template jsFunction<std::string>("windowTests.name")().get() == "editor", "The second window did not answer");
                check(windows.connectionCount() == 3, "Opening the same page again opened another window");  // main, early, editor
                // A change made from one window is seen by both (shared cppFunction, pushed jsFunction).
                windows.window("editor").jsFunction("windowTests.bump")();
                check(windows.saw("main", 1) && windows.saw("editor", 1), "A change made in one window did not reach both");
                // Closing the second window leaves the first usable.
                check(app.requestClose(secondPage), "The close request of the second window was refused");
                for (int attempt = 0; attempt < 200 && app.requestClose(secondPage); ++attempt)
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                check(!app.requestClose(secondPage), "The second window did not close");
                check(windows.window("main").template jsFunction<std::string>("windowTests.name")().get() == "main",
                      "The first window is not usable after the second closed");
                // Opened again, it shares the state again.
                windows.forget("editor");
                app.openSecondaryWindow(secondPage, options);
                check(windows.ready("editor"), "The second window did not reopen");
                windows.window("main").jsFunction("windowTests.bump")();
                check(windows.saw("editor", 2) && windows.saw("main", 2), "The reopened window does not share the state");
                // A request that the loop runs after the first window closed, in the same pass, is refused: the window it
                // would build would be destroyed with the first one at once, and its caller told it exists (#646). Both
                // operations are queued from one operation of the interface thread, so the next pass runs them in order.
                enum class Late { pending, opened, refused, failed };
                std::atomic<Late> late{Late::pending};
                std::atomic<bool> closeAccepted{false};
                const auto        executor = app.uiExecutor();
                OnInterfaceThread lateOpen(executor, [&]() noexcept {
                    try {
                        app.openSecondaryWindow("second-window.html?name=late");
                        late = Late::opened;
                    } catch (const std::logic_error&) {
                        late = Late::refused;
                    } catch (...) {
                        late = Late::failed;
                    }
                });
                OnInterfaceThread closeThenOpen(executor, [&]() noexcept {
                    closeAccepted = app.requestClose();
                    lateOpen.start();
                });
                auto              lateOutcome  = lateOpen.outcome();
                auto              closeOutcome = closeThenOpen.outcome();
                closeThenOpen.start();
                check(closeOutcome.wait_for(std::chrono::seconds(20)) == std::future_status::ready && closeOutcome.get() == Outcome::ran,
                      "The operation that closes the first window did not run");
                check(closeAccepted, "The close request of the first window was refused");
                check(lateOutcome.wait_for(std::chrono::seconds(20)) == std::future_status::ready, "The late request did not complete");
                const auto lateRan = lateOutcome.get() == Outcome::ran;
                check(late != Late::failed, "A request made as the first window closed failed with an unexpected exception");
                // These frontends close the first window when the request runs, so the late request sees it closed; WebView2
                // posts WM_CLOSE and may legitimately open the window before the first one closes it.
                if constexpr (std::same_as<Frontend, webfront::frontend::WebKitGTKFrontend> || std::same_as<Frontend, webfront::frontend::WKWebViewFrontend>)
                    check(lateRan && late == Late::refused, "A second window was opened after the first one had closed");
                return;
            }
            check(app.requestClose(), "The close request of the first window was refused");
        } catch (const std::exception& error) {
            failure = error.what();
            app.requestClose();
        }
    });
    struct Join {
        SecondWindows& windows;
        std::thread&   thread;
        ~Join() {
            windows.abandon();
            thread.join();
        }
    };
    {
        Join join{windows, host};
        app.show("second-window.html");
        lifecycleStage = LifecycleStage::windowClosed;
    }
    if (!failure.empty())
        throw std::runtime_error(failure);
    if constexpr (App::supportsSecondaryWindow) {
        if (app.requestClose(secondPage))
            throw std::runtime_error("The second window survived the first");
        bool refused = false;
        try {
            app.openSecondaryWindow(secondPage);
        } catch (const std::logic_error&) {
            refused = true;
        }
        if (!refused)
            throw std::runtime_error("A second window was accepted after show() returned");
    }
    return 0;
}

// What may still hold the view of a closed secondary window when the frontend releases it (#702): under WKWebView, a
// reference the test takes, as the system may take one (an autorelease pool, an animation, a pending transaction). The
// window's page must end all the same, when the window closes and not when the last reference goes.
class LingeringView {
#if defined(WEBFRONT_EMBED_WKWEBVIEW) && defined(__APPLE__)
    id view = nullptr;
#endif

public:
    void hold([[maybe_unused]] App& app, [[maybe_unused]] const std::string& page) {
#if defined(WEBFRONT_EMBED_WKWEBVIEW) && defined(__APPLE__)
        if constexpr (std::same_as<Frontend, webfront::frontend::WKWebViewFrontend>) {
            namespace wk = webfront::frontend::detail::wkwebview;
            webfront::frontend::invokeOnUIThread(app.uiExecutor(), [&] {
                const auto& secondary = wk::Windows::instance().secondary;
                const auto  found     = secondary.find(page);
                if (found == secondary.end())
                    throw std::runtime_error("The secondary window to hold is not open");
                view = wk::send(found->second->view, "retain");
            });
        }
#endif
    }
    void release([[maybe_unused]] App& app) {
#if defined(WEBFRONT_EMBED_WKWEBVIEW) && defined(__APPLE__)
        if (view)
            webfront::frontend::invokeOnUIThread(app.uiExecutor(), [&] {
                webfront::frontend::detail::wkwebview::send<void>(std::exchange(view, nullptr), "release");
            });
#endif
    }
};

// A closed secondary window ends its page, hence its connection, with the window (#702): opened and closed several times
// in a row, each window disconnects within a bound far below what an engine releasing its page lazily may take (WKWebView
// kept the closed inspector window connected for more than thirty seconds). The first window stays connected throughout.
// Every other pass, something still holds the closed window's view (LingeringView): the page must end all the same.
int checkSecondaryClose() {
    if constexpr (!App::supportsSecondaryWindow) {
        return 0;
    } else {
        constexpr const char* page   = "second-window.html?name=closing";
        constexpr int         passes = 5;
        App                   app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
        lifecycleStage = LifecycleStage::startingInstrumented;
        SecondWindows windows;
        windows.setup(app);
        std::string failure;
        std::thread host([&] {
            try {
                const auto check = [&](bool condition, const std::string& message) {
                    if (!condition)
                        throw std::runtime_error(message);
                };
                // The connections the server holds, polled until `expected` or the bound.
                const auto connections = [&](std::size_t expected, std::chrono::milliseconds bound) {
                    const auto deadline = std::chrono::steady_clock::now() + bound;
                    while (app.connectedBrowsers() != expected && std::chrono::steady_clock::now() < deadline)
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    return app.connectedBrowsers();
                };
                check(windows.ready("main"), "The first window did not connect");
                check(connections(1, std::chrono::seconds(5)) == 1, "The first window is not the only connection");
                for (int pass = 1; pass <= passes; ++pass) {
                    const auto at = " (pass " + std::to_string(pass) + " of " + std::to_string(passes) + ")";
                    app.openSecondaryWindow(page);
                    check(windows.ready("closing"), "The secondary window did not connect" + at);
                    check(connections(2, std::chrono::seconds(5)) == 2, "The secondary window is not the second connection" + at);
                    LingeringView lingering;
                    if (pass % 2 == 0)
                        lingering.hold(app, page);
                    check(app.requestClose(page), "The close request of the secondary window was refused" + at);
                    for (int attempt = 0; attempt < 200 && app.requestClose(page); ++attempt)
                        std::this_thread::sleep_for(std::chrono::milliseconds(25));
                    check(!app.requestClose(page), "The closed secondary window is still open" + at);
                    const auto left = connections(1, std::chrono::seconds(3));
                    lingering.release(app);
                    check(left == 1, "The closed secondary window did not disconnect: " + std::to_string(left) + " connections" + at);
                    windows.forget("closing");
                    check(windows.window("main").template jsFunction<std::string>("windowTests.name")().get() == "main",
                          "The first window is not usable after the secondary one closed" + at);
                }
                check(app.requestClose(), "The close request of the first window was refused");
            } catch (const std::exception& error) {
                failure = error.what();
                app.requestClose();
            }
        });
        struct Join {
            SecondWindows& windows;
            std::thread&   thread;
            ~Join() {
                windows.abandon();
                thread.join();
            }
        };
        {
            Join join{windows, host};
            app.show("second-window.html");
            lifecycleStage = LifecycleStage::windowClosed;
        }
        if (!failure.empty())
            throw std::runtime_error(failure);
        return 0;
    }
}

// The application on a thread of its own, for a frontend that allows it; the others must refuse with a diagnostic
// instead of opening a window off the main thread.
template <typename Application>
int checkHostThread() {
    lifecycleStage = LifecycleStage::startingInstrumented;
    const webfront::WebFrontConfig config{.documentRoot = std::filesystem::current_path()};
    // Only WKWebView and WebKitGTK reach this branch (CEF has no host-thread case, cmake/Frontends.cmake): both check their
    // thread before touching the toolkit and say "main thread". A future frontend that declares requiresMainThread
    // without such a check would open here; the watchdog then fails the case instead of letting it hang.
    if constexpr (webfront::frontend::requiresMainThread<typename Application::FrontendProvider>) {
        std::string diagnostic;
        std::thread secondary([&] {
            try {
                Application app(config);
                app.show("host-close.html");
            } catch (const std::exception& error) {
                diagnostic = error.what();
            }
        });
        secondary.join();
        if (diagnostic.find("main thread") == std::string::npos)
            throw std::runtime_error("Opening off the main thread was not refused with a diagnostic: '" + diagnostic + "'");
        return 0;
    } else {
        HostSession<Application>        session;
        webfront::UIThread<Application> ui(
            config,
            [&](Application& app) {
                session.setup(app);
            },
            "host-close.html");
        const auto answer = session.exchange();  // this thread stays the host's
        if (!ui.running())
            throw std::runtime_error("The session ended before the host stopped it");
        ui.stop();
        lifecycleStage = LifecycleStage::windowClosed;
        if (answer != "host-from-page")
            throw std::runtime_error("The host thread did not exchange with the page: '" + answer + "'");
        return 0;
    }
}

// The program's start, taken before main so that the toolkit's initialization is part of what startup-time measures.
const auto programStart = std::chrono::steady_clock::now();

// How long the window takes to reach a working bridge: the page asks the host, which prints the time since the start of the
// program, including the frontend's initialization (#611). The CTest case StartupTime-* runs it with fresh profile directories (cold) or after a first run
// (warm).
int checkStartupTime() {
    const auto begin = programStart;
    App        app(webfront::WebFrontConfig{.documentRoot = std::filesystem::current_path()});
    lifecycleStage = LifecycleStage::startingInstrumented;
    HostSession<App> session;
    session.setup(app);
    std::string answer;
    long long   readyMilliseconds = -1;
    std::thread host([&] {
        try {
            answer            = session.exchange();
            readyMilliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
            // The answer can come before the first frame: the window is shown at the first frame or, at the latest, one second
            // after the load, so the close waits for that milestone to be traced (RunStartupTime.cmake requires it).
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            app.requestClose();  // also on an empty answer: the check below reports it
        } catch (const std::exception& error) {
            answer = error.what();
            app.requestClose();  // fail now instead of waiting for the script's timeout
        }
    });
    struct Join {
        HostSession<App>& session;
        std::thread&      thread;
        ~Join() {
            session.abandon();
            thread.join();
        }
    };
    {
        Join join{session, host};
        app.show("host-close.html");
        lifecycleStage = LifecycleStage::windowClosed;
    }
    if (answer != "host-from-page")
        throw std::runtime_error("The page did not answer the host: '" + answer + "'");
    std::cout << "startup-time: ready " << readyMilliseconds << " ms" << std::endl;
    return 0;
}

int run(std::string_view mode) {
    std::map<std::string_view, int (*)()> cases;
    cases.emplace(
        "content-policy",
        +[] {
            return checkContentPolicy(false);
        });
    cases.emplace(
        "navigation-allow-list",
        +[] {
            return checkContentPolicy(true);
        });
    cases.emplace(
        "no-bridge",
        +[] {
            return show("no-bridge.html");
        });
    cases.emplace(
        "early-close",
        +[] {
            return show("no-bridge.html?early-close");
        });
    cases.emplace(
        "rejected-ready",
        +[] {
            return show("rejected-ready.html");
        });
    cases.emplace(
        "path-encoding",
        +[] {
            return show("encoded path %23.html?x=1#example");
        });
    cases.emplace("navigation-failure", expectNavigationFailure);
    cases.emplace("ui-executor", checkUIExecutor);
    cases.emplace("native-window", checkNativeWindow);
    cases.emplace("second-open", checkSecondOpen);
    cases.emplace("host-close", checkHostClose);
    cases.emplace("second-window", checkSecondWindow);
    cases.emplace("secondary-close", checkSecondaryClose);
    cases.emplace("startup-time", checkStartupTime);
    cases.emplace(
        "host-thread",
        +[] {
            return checkHostThread<App>();
        });
    cases.emplace("view-association", checkViewAssociation);
    cases.emplace("stage-report", checkStageReport);
    const auto selected = cases.find(mode);
    if (selected == cases.end())
        throw std::runtime_error("Unknown lifecycle scenario");
    return selected->second();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && (std::string_view(argv[1]) == "watchdog-probe" || std::string_view(argv[1]) == "watchdog-uninstrumented-probe")) {
            LifecycleWatchdog watchdog(std::chrono::seconds(1));
            if (std::string_view(argv[1]) == "watchdog-probe")
                lifecycleStage = LifecycleStage::associationSecondSocket;
            std::this_thread::sleep_for(std::chrono::seconds(5));
            return 0;
        }
#ifdef WEBFRONT_EMBED_CEF
        // CEF subprocesses must dispatch before starting any test threads.
        webfront::detail::ensureFrontendInitialized<Frontend>();
#endif
        LifecycleWatchdog watchdog(std::chrono::seconds(45));
#ifndef WEBFRONT_EMBED_CEF
        webfront::detail::ensureFrontendInitialized<Frontend>();
#endif
        return argc == 2 ? run(argv[1]) : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
