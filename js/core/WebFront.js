/// @brief Browser-side WebFront bridge.

(function (global) {
    "use strict";

    const Command = Object.freeze({
        handshake: 0,
        ack: 1,
        textCommand: 2,
        callFunction: 3,
        functionReturn: 4,
        domBatch: 5,
        cancelCall: 6,
        streamItem: 7,
    });

    const TextCommand = Object.freeze({debugLog: 0, injectScript: 1});

    const ParamType = Object.freeze({
        undefined: 0,
        booleanTrue: 1,
        booleanFalse: 2,
        number: 3,
        smallString: 4,
        string: 5,
        exception: 6,
        smallArrayU8: 7,
        arrayU8: 8,
        array8: 9,
        arrayU16: 10,
        array16: 11,
        arrayU32: 12,
        array32: 13,
        arrayU64: 14,
        array64: 15,
        arrayFloat: 16,
        arrayDouble: 17,
        tuple: 18,
        longString: 19,
        list: 20,
    });

    const arrayTypes = new Map([
        [Uint8Array, {code: ParamType.arrayU8, bytes: 1, getter: "getUint8", setter: "setUint8"}],
        [Int8Array, {code: ParamType.array8, bytes: 1, getter: "getInt8", setter: "setInt8"}],
        [Uint16Array, {code: ParamType.arrayU16, bytes: 2, getter: "getUint16", setter: "setUint16"}],
        [Int16Array, {code: ParamType.array16, bytes: 2, getter: "getInt16", setter: "setInt16"}],
        [Uint32Array, {code: ParamType.arrayU32, bytes: 4, getter: "getUint32", setter: "setUint32"}],
        [Int32Array, {code: ParamType.array32, bytes: 4, getter: "getInt32", setter: "setInt32"}],
        [BigUint64Array, {code: ParamType.arrayU64, bytes: 8, getter: "getBigUint64", setter: "setBigUint64"}],
        [BigInt64Array, {code: ParamType.array64, bytes: 8, getter: "getBigInt64", setter: "setBigInt64"}],
        [Float32Array, {code: ParamType.arrayFloat, bytes: 4, getter: "getFloat32", setter: "setFloat32"}],
        [Float64Array, {code: ParamType.arrayDouble, bytes: 8, getter: "getFloat64", setter: "setFloat64"}],
    ]);

    const arrayCodes = new Map(Array.from(arrayTypes, ([constructor, spec]) => [spec.code, {...spec, constructor}]));

    /// The launch secret of an embedded view: defined by the adapter before any script of the page, taken here when
    /// WebFront.js loads and removed from the window, then kept for every handshake of this page (a reconnection presents
    /// it again). Anything that is not the expected 64 hexadecimal characters is ignored, so a script cannot inject other bytes.
    function takeViewSecret() {
        const descriptor = Object.getOwnPropertyDescriptor(global, "__webfrontView");
        if (!descriptor) return "";
        delete global.__webfrontView;
        const value = descriptor.value;
        return typeof value === "string" && /^[0-9a-f]{64}$/.test(value) ? value : "";
    }

    const viewSecret = takeViewSecret();

    function nativeIsLittleEndian() {
        const word = new Uint32Array([0x110000ff]);
        return new Uint8Array(word.buffer)[0] === 0xff;
    }

    /// Wire type -> decoder, so decodeValue stays a lookup instead of a chain of comparisons.
    /// Every typed array code shares one entry; the handler reads the width back off the code.
    const valueDecoders = new Map([
        [ParamType.undefined, () => ({value: null, bytes: 1})],
        [ParamType.booleanTrue, () => ({value: true, bytes: 1})],
        [ParamType.booleanFalse, () => ({value: false, bytes: 1})],
        [ParamType.number, (bridge, type, view, offset) => bridge.decodeNumber(view, offset)],
        [ParamType.smallString, (bridge, type, view, offset) => bridge.decodeString(type, view, offset)],
        [ParamType.string, (bridge, type, view, offset) => bridge.decodeString(type, view, offset)],
        [ParamType.longString, (bridge, type, view, offset) => bridge.decodeString(type, view, offset)],
        [ParamType.exception, (bridge, type, view, offset) => bridge.decodeException(view, offset)],
        [ParamType.tuple, (bridge, type, view, offset) => bridge.decodeTuple(view, offset)],
        [ParamType.list, (bridge, type, view, offset) => bridge.decodeList(view, offset)],
    ]);

    for (const code of [ParamType.smallArrayU8, ...arrayCodes.keys()])
        valueDecoders.set(code, (bridge, type, view, offset) => bridge.decodeTypedArray(type, view, offset));

    /// A list the application sends as one value of homogeneous elements, built by webFront.list(): a plain JavaScript
    /// array stays a tuple, whose elements may differ and which holds at most 255 of them.
    class WebFrontList {
        /// Keeps a copy of the elements.
        constructor(items) {
            this.items = Array.from(items);
        }
    }

    /// The list a value is sent as, null when it is not one: a webFront.list(), a Set (its values) or a Map (its entries,
    /// each a tuple of a key and a value).
    function asList(value) {
        if (value instanceof WebFrontList) return value;
        return value instanceof Map || value instanceof Set ? new WebFrontList(value) : null;
    }

    /// The shape of a wire value: the elements of a list must have shapes that agree. Strings share a shape whatever their
    /// length header, typed arrays one per element type (the compact and the regular Uint8Array alike), a tuple has the
    /// shapes of its fields (`f`) and a list the shape its elements share (`e`, absent while none is known). The absence of
    /// a value agrees with any shape, as an empty list does with any list.
    const noShape = Object.freeze({k: "u"});

    function wireShape(type) {
        switch (type) {
        case ParamType.undefined:
            return noShape;
        case ParamType.booleanTrue:
        case ParamType.booleanFalse:
            return {k: "b"};
        case ParamType.number:
            return {k: "n"};
        case ParamType.smallString:
        case ParamType.string:
        case ParamType.longString:
            return {k: "s"};
        case ParamType.exception:
            return {k: "e"};
        case ParamType.smallArrayU8:
            return {k: "a", c: ParamType.arrayU8};
        default:
            return {k: "a", c: type};
        }
    }

    /// The shape two shapes agree on, null when they do not.
    function unifyShapes(first, second) {
        if (second.k === "u") return first;
        if (first.k === "u") return second;
        if (first.k !== second.k) return null;
        switch (first.k) {
        case "a":
            return first.c === second.c ? first : null;
        case "(": {
            if (first.f.length !== second.f.length) return null;
            const fields = [];
            for (let index = 0; index < first.f.length; ++index) {
                const field = unifyShapes(first.f[index], second.f[index]);
                if (!field) return null;
                fields.push(field);
            }
            return {k: "(", f: fields};
        }
        case "[": {
            if (!second.e) return first;
            if (!first.e) return second;
            const element = unifyShapes(first.e, second.e);
            return element ? {k: "[", e: element} : null;
        }
        default:
            return first;
        }
    }

    /// Tuples and lists nest at most this deep inside a list element, as in the C++ codec (ADR-003).
    const maxListTupleDepth = 32;

    function tooDeep() {
        return new TypeError(`WebFront list elements nest tuples and lists at most ${maxListTupleDepth} deep`);
    }

    function isTypedArray(value) {
        return ArrayBuffer.isView(value) && !(value instanceof DataView);
    }

    /// Short Uint8Array payloads use the compact smallArrayU8 header. Sizing and encoding must agree on
    /// this, so both go through here: a disagreement would mis-size the send buffer.
    function typedArrayHeaderSize(value) {
        return value instanceof Uint8Array && value.length < 256 ? 2 : 5;
    }

    /// A string of 255 bytes or less has a 1-byte length, up to 65535 a 2-byte one, beyond a 4-byte one (longString).
    function stringHeaderSize(length) {
        if (length > 0xffffffff)
            throw new RangeError("WebFront strings cannot exceed 4294967295 UTF-8 bytes");
        return length < 256 ? 2 : length < 65536 ? 3 : 5;
    }

    /// Codes of the failures the bridge itself reports; they start with "webfront.", which an application cannot use.
    const BridgeCode = Object.freeze({
        generic: "webfront.error",
        notFound: "webfront.notFound",
        malformed: "webfront.malformed",
        disconnected: "webfront.disconnected",
        cancelled: "webfront.cancelled",
        timeout: "webfront.timeout",
    });
    const reservedPrefix = "webfront.";
    // Calls and returns: command, count, two reserved bytes, a 32-bit call identifier and the size of the payload.
    const headerBytes = 12;
    const lastCallId = 0xffffffff;
    const validCode = /^[A-Za-z0-9._:-]{1,64}$/;

    /// The errors that WebFront made, or received from C++ with their code: only they may carry a reserved code to the other side.
    const bridgeErrors = new WeakSet();

    /// An Error with a read-only `code`, known to the bridge as its own.
    function bridgeError(code, message) {
        const error = new Error(message);
        // Not writable: user code could otherwise rewrite the code of an error of the bridge to forge a reserved one.
        Object.defineProperty(error, "code", {value: code, enumerable: true, writable: false, configurable: false});
        bridgeErrors.add(error);
        return error;
    }

    /// The code an exception is sent with: the `code` of an Error rejected by the application when it is well formed and not
    /// reserved, otherwise the generic code. A reserved code is kept only on an error of the bridge.
    function exceptionCode(error) {
        let code;
        try {
            code = error !== null && typeof error === "object" ? error.code : undefined;
        } catch {
            return BridgeCode.generic;  // a `code` accessor that throws must not leave the C++ call unanswered
        }
        if (typeof code !== "string" || !validCode.test(code))
            return BridgeCode.generic;
        if (code.startsWith(reservedPrefix) && !bridgeErrors.has(error))
            return BridgeCode.generic;
        return code;
    }

    /// The text of a rejection, whatever the rejected value: a `message` accessor or a `toString` that throws gives a fixed text.
    function exceptionText(error) {
        try {
            return error instanceof Error ? String(error.message) : String(error);
        } catch {
            return "JavaScript exception whose message cannot be read";
        }
    }

    function isNonNegativeInteger(candidate) {
        return Number.isSafeInteger(candidate) && candidate >= 0;
    }

    function requireBytes(view, offset, count, description) {
        const wellFormed = isNonNegativeInteger(offset) && isNonNegativeInteger(count);
        if (!wellFormed || offset + count > view.byteLength)
            throw new RangeError(`Truncated ${description}`);
    }

    class WebFrontBridge {
        /// The WebSocket address of the page that serves this script: wss:// on an https:// page, where a browser blocks ws://
        /// as mixed content. Its path is the page's directory, which tells the server the space of a page loaded under one
        /// (BasicWF::spaces: a page of /s/abc/ connects to ws://host/s/abc/); the server ignores it otherwise.
        static defaultUrl(location = global.location) {
            const path = typeof location.pathname === "string" ? location.pathname.slice(0, location.pathname.lastIndexOf("/") + 1) : "";
            return `${location.protocol === "https:" ? "wss:" : "ws:"}//${location.host}${path}`;
        }

        /// The largest message the C++ side accepts by default (http::defaultMaxMessageSize): a policy with another
        /// maxMessageSize needs the same value in `maxMessageBytes` of the bridge.
        static get defaultMaxMessageBytes() {
            return 64 * 1024 * 1024;
        }

        constructor(url = WebFrontBridge.defaultUrl()) {
            this.maxMessageBytes = WebFrontBridge.defaultMaxMessageBytes;
            this.state = "uninitialized";
            this.littleEndian = false;
            this.nextCallId = 1;
            this.pendingCalls = new Map();
            /// What an inspector of the developer environment installs to follow this bridge, null otherwise: its
            /// `call(name, resolve, reject)` returns the pair that settles a call to C++ in its place, and its `jsCall(name)`
            /// is told each JavaScript function that C++ calls. Without one the bridge records nothing.
            this.probe = null;
            /// The delay in milliseconds after which a call to C++ without its own `timeout` rejects; 0 waits for ever.
            this.defaultTimeout = 0;
            /// The identifiers of abandoned calls that C++ has not answered: its work may still run, so they are not given to
            /// another call. A late answer is dropped and frees its identifier.
            this.abandonedCallIds = new Set();
            /// Why `ready` was rejected, null otherwise.
            this.readyError = null;
            this.readySettled = false;
            /// Names this page to C++ (`ui.pageId()`) in each of its handshakes: 32 hexadecimal characters drawn at this load.
            /// A claim of the page, not a proof of who it is.
            this.pageId = Array.from(global.crypto.getRandomValues(new Uint8Array(16)), byte => byte.toString(16).padStart(2, "0")).join("");
            this.url = url;
            this.connectionState = "connecting";
            this.reconnectOptions = null;
            this.reconnectTimer = null;
            this.attemptsMade = 0;
            this.listeners = {disconnect: new Set(), reconnect: new Set(), change: new Set()};
            this.readyPromise = new Promise((resolve, reject) => {
                this.resolveReady = resolve;
                this.rejectReady = reject;
            });
            // Without this, a page that never touches webFront.ready would see an "unhandled
            // promise rejection" warning if the initial connection fails. Application code still
            // gets its own independent settlement via .then()/.catch()/await on the same promise;
            // attaching a handler here doesn't consume or affect those.
            this.readyPromise.catch(() => {});
            this.renewBound();
            this.open();
        }

        /// The `bound` of the connection being opened: each one has its own browser client to bind.
        renewBound() {
            this.boundPromise = new Promise((resolve, reject) => {
                this.resolveBound = resolve;
                this.rejectBound = reject;
            });
            this.boundPromise.catch(() => {});
        }

        open() {
            const socket = new WebSocket(this.url, "WebFront_0.1");
            this.socket = socket;
            socket.binaryType = "arraybuffer";
            socket.onopen = () => this.handshake();
            socket.onmessage = event => this.onMessage(event.data);
            socket.onclose = event => {
                const detail = event.wasClean ? `code=${event.code} reason=${event.reason}` : "connection lost";
                const error = bridgeError(BridgeCode.disconnected, `WebFront connection closed: ${detail}`);
                this.settleReadyRejected(error);
                this.rejectBound(error);  // a no-op once settled
                for (const pending of this.pendingCalls.values())
                    pending.reject(error);
                this.pendingCalls.clear();
                this.abandonedCallIds.clear();  // nothing of this connection will arrive any more
                this.state = "closed";
                console.log(`[WebFront close] ${detail}`);
                this.closed(error);
            };
            socket.onerror = () => {
                const error = new Error("WebFront connection failed");
                this.settleReadyRejected(error);
                this.rejectBound(error);
                console.error("[WebFront socket error]", error);
            };
        }

        /// "connecting", "connected", "reconnecting" or "closed" (for good: no new attempt will be made).
        get connection() {
            return this.connectionState;
        }

        get reconnect() {
            return this.reconnectOptions;
        }

        /// Opt in to reconnection: `true`, or `{attempts, delay, maxDelay}` (by default without limit, from 250 ms doubling
        /// up to 10 s, each wait drawn between half of it and all of it). It applies to a connection that was linked, or is
        /// still connecting for the first time and then links. `false` or null stops trying.
        set reconnect(value) {
            if (!value) {
                this.reconnectOptions = null;
                if (this.connectionState === "reconnecting") {
                    clearTimeout(this.reconnectTimer);
                    this.socket.onclose = null;
                    this.socket.onerror = null;
                    this.socket.close();
                    this.state = "closed";
                    // Nothing else would settle the `bound` of the attempt given up.
                    this.rejectBound(bridgeError(BridgeCode.disconnected, "WebFront stopped reconnecting"));
                    this.changeConnection("closed");
                }
                return;
            }
            const {attempts = Infinity, delay = 250, maxDelay = 10000} = value === true ? {} : value;
            if (!(attempts >= 1 && delay >= 0 && maxDelay >= delay && maxDelay <= 0x7fffffff))
                throw new RangeError("A reconnection takes attempts of at least 1 and 0 <= delay <= maxDelay <= 2147483647 milliseconds");
            this.reconnectOptions = {attempts, delay, maxDelay};
        }

        /// `handler(error)` each time a linked connection is lost. Returns what removes it.
        onDisconnect(handler) {
            return this.listen("disconnect", handler);
        }

        /// `handler()` each time the page is linked again, to a new `UI` on the C++ side. Returns what removes it.
        onReconnect(handler) {
            return this.listen("reconnect", handler);
        }

        /// `handler(connection)` each time `connection` changes. Returns what removes it.
        onConnectionChange(handler) {
            return this.listen("change", handler);
        }

        listen(kind, handler) {
            if (typeof handler !== "function")
                throw new TypeError("A connection handler is a function");
            const entry = {handler};
            this.listeners[kind].add(entry);
            return () => { this.listeners[kind].delete(entry); };
        }

        notify(kind, value) {
            for (const {handler} of [...this.listeners[kind]]) {
                try {
                    handler(value);
                } catch (error) {
                    console.error(`[WebFront ${kind} handler]`, error);
                }
            }
        }

        changeConnection(connection) {
            if (this.connectionState === connection)
                return;
            this.connectionState = connection;
            this.notify("change", connection);
        }

        /// A socket closed: tries again when asked to, for a page that had been linked.
        closed(error) {
            const lost = this.connectionState === "connected";
            const options = this.reconnectOptions;
            const again = options && (lost || this.connectionState === "reconnecting") && this.attemptsMade < options.attempts;
            // From now on `bound` is that of the connection to come: the former one no longer binds anything.
            if (again)
                this.renewBound();
            this.changeConnection(again ? "reconnecting" : "closed");
            if (lost)
                this.notify("disconnect", error);
            // A handler may have stopped the reconnection.
            if (again && this.reconnectOptions) {
                const wait = Math.min(options.maxDelay, options.delay * 2 ** this.attemptsMade);
                ++this.attemptsMade;
                this.reconnectTimer = setTimeout(() => this.open(), wait / 2 + Math.random() * wait / 2);
            }
        }

        /// Resolves once the WebSocket handshake is acknowledged, rejects if the initial connection
        /// closes or fails before that. Does not reflect later disconnects; see pendingCalls/state.
        get ready() {
            return this.readyPromise;
        }

        /// Resolves once this browser client holds the cookie that binds the read URLs given to this page (ADR-020), and
        /// rejects, with an explicit error, when the exchange fails or the browser refuses the cookie: bound reads
        /// then fail, without falling back to the token alone. C++ starts it right after the handshake.
        get bound() {
            return this.boundPromise;
        }

        /// Exchanges the one-time secret received through the bridge for the cookie of this client, then checks that the
        /// browser kept it. The secret is single use; the cookie is HttpOnly, so the page never reads it.
        async bindClient(secret) {
            const resolve = this.resolveBound, reject = this.rejectBound;  // those of this connection
            // Absolute and pinned to the origin of the application: a <base href> in the page must never redirect the
            // one-time secret to another host, and a redirect must never carry it away.
            const base = global.location.origin + "/webfront/services/bind/";
            const pinned = {credentials: "same-origin", mode: "same-origin", redirect: "error", cache: "no-store"};
            try {
                const exchange = await fetch(base + encodeURIComponent(secret), pinned);
                if (!exchange.ok) throw new Error(`the server refused the exchange (HTTP ${exchange.status})`);
                const client = exchange.headers.get("X-WebFront-Client");
                if (!client) throw new Error("the server did not name the client");
                const check = await fetch(base + "check/" + encodeURIComponent(client), pinned);
                if (!check.ok) throw new Error("the browser refused the binding cookie");
                resolve();
            } catch (error) {
                const failure = new Error(`WebFront could not bind this browser for reads: ${error.message || error}`);
                reject(failure);
                console.error("[WebFront binding]", failure);
            }
        }

        /// Rejects the initial-readiness promise at most once, and only while still waiting on the
        /// handshake. A failed connection typically fires both `error` and `close`, and a later
        /// disconnect (after linking) must not re-settle an already-resolved `ready`; this guard
        /// makes every one of those cases a harmless no-op after the first settlement.
        settleReadyRejected(error) {
            if (this.readySettled || this.state === "linked") return;
            this.readySettled = true;
            this.readyError = error;
            this.rejectReady(error);
        }

        handshake() {
            this.state = "handshaking";
            // An embedded frontend gives its view a per-launch secret at the start of the document (ADR-020). It was taken
            // out of the window when this script loaded, so the page does not keep reading it; the system browser has none.
            const secret = viewSecret;
            const header = [Command.handshake, nativeIsLittleEndian() ? 0 : 1];
            for (const character of secret + this.pageId) header.push(character.charCodeAt(0) & 0x7f);
            this.socket.send(new Uint8Array(header));
        }

        onMessage(buffer) {
            const view = new DataView(buffer);
            requireBytes(view, 0, 1, "message header");
            switch (view.getUint8(0)) {
            case Command.ack:
                requireBytes(view, 0, 2, "acknowledgement");
                if (this.state === "handshaking") {
                    this.littleEndian = view.getUint8(1) === 0;
                    this.state = "linked";
                    const again = this.connectionState === "reconnecting";
                    this.attemptsMade = 0;
                    this.readySettled = true;
                    this.resolveReady();  // a no-op once settled
                    this.changeConnection("connected");
                    if (again)
                        this.notify("reconnect");
                }
                break;
            case Command.textCommand:
                this.handleTextCommand(view);
                break;
            case Command.callFunction:
                this.callJsFunction(view);
                break;
            case Command.domBatch:
                try {
                    if (view.byteLength > 1024 * 1024) throw new RangeError("DOM batch exceeds 1 MiB");
                    if (!this.domBatchHandler) throw new Error("DOM interpreter is not installed");
                    this.domBatchHandler(new Uint8Array(buffer));
                } catch (error) {
                    const id = view.byteLength >= 6 ? view.getUint32(2, true) : 0;
                    this.cppFunction("wfDom.rejected")(id, String(error.message || error).slice(0, 4096)).catch(() => {});
                }
                break;
            case Command.functionReturn:
                this.handleFunctionReturn(view);
                break;
            case Command.streamItem:
                this.handleStreamItem(view);
                break;
            default:
                throw new Error(`Unsupported WebFront command ${view.getUint8(0)}`);
            }
        }

        handleTextCommand(view) {
            requireBytes(view, 0, 4, "text command header");
            const length = view.getUint16(2);
            requireBytes(view, 4, length, "text command payload");
            const text = new TextDecoder("utf-8").decode(new Uint8Array(view.buffer, view.byteOffset + 4, length));
            switch (view.getUint8(1)) {
            case TextCommand.debugLog:
                console.log(text);
                break;
            case TextCommand.injectScript: {
                const script = document.createElement("script");
                script.text = text;
                (document.body ?? document.head ?? document.documentElement).appendChild(script);
                break;
            }
            default:
                throw new Error(`Unsupported WebFront text command ${view.getUint8(1)}`);
            }
        }

        callJsFunction(message) {
            requireBytes(message, 0, headerBytes, "function call header");
            const count = message.getUint8(1);
            const callId = message.getUint32(4, this.littleEndian);
            if (count === 0)
                throw new Error("Function call has no function name");
            const payloadSize = message.getUint32(8, this.littleEndian);
            requireBytes(message, headerBytes, payloadSize, "function call payload");
            const payload = new DataView(message.buffer, message.byteOffset + headerBytes, payloadSize);
            const [names, nameBytes] = this.decodeParameters(1, payload);
            const [parameters, parameterBytes] = this.decodeParameters(count - 1, payload, nameBytes);
            if (nameBytes + parameterBytes !== payloadSize)
                throw new Error("Function call contains trailing payload data");
            this.probe?.jsCall(names[0]);
            const asked = this.socket;
            let execution;
            try {
                execution = this.executeFunction(names[0], parameters);
            } catch (error) {
                this.reportCallFailure(callId, error);
                return;
            }
            // callId 0 means the caller is not waiting for anything, so there is nothing to send back.
            if (callId !== 0)
                Promise.resolve(execution).then(
                    value => { if (this.socket === asked) this.reportCallSuccess(callId, value); },
                    error => { if (this.socket === asked) this.sendFunctionError(callId, error); });
        }

        reportCallFailure(callId, error) {
            if (callId === 0)
                console.error("[WebFront JavaScript call]", error);
            else
                this.sendFunctionError(callId, error);
        }

        reportCallSuccess(callId, value) {
            try {
                this.sendFunctionReturn(callId, value);
            } catch (error) {
                this.sendFunctionError(callId, error);
            }
        }

        executeFunction(name, args) {
            // The exchange of the read binding belongs to the bridge that received the call, not to a global singleton.
            if (name === "wfBind.exchange")
                return this.bindClient(...args);
            const path = name.split(".");
            const member = path.pop();
            let context = global;
            for (const component of path) {
                if (context == null || !(component in context))
                    throw bridgeError(BridgeCode.notFound, `JavaScript namespace '${component}' was not found while resolving '${name}'`);
                context = context[component];
            }
            if (context == null || typeof context[member] !== "function")
                throw bridgeError(BridgeCode.notFound, `JavaScript function '${name}' was not found`);
            return context[member](...args);
        }

        handleFunctionReturn(message) {
            requireBytes(message, 0, headerBytes, "function return header");
            const callId = message.getUint32(4, this.littleEndian);
            const pending = this.pendingCalls.get(callId);
            if (!pending) {
                if (this.abandonedCallIds.delete(callId))
                    return;  // the answer to a call that was abandoned meanwhile
                throw new Error(`Function return has unknown call id ${callId}`);
            }
            this.pendingCalls.delete(callId);

            // A decode failure has to settle the pending call rather than escape into the socket handler,
            // otherwise the caller's promise would hang forever.
            try {
                this.settleReturn(pending, message);
            } catch (error) {
                if (error instanceof Error && error.code === undefined) {
                    Object.defineProperty(error, "code", {value: BridgeCode.malformed, enumerable: true, writable: false, configurable: false});
                    bridgeErrors.add(error);
                }
                pending.reject(error);
            }
        }

        /// One value of a stream; its functionReturn ends it.
        handleStreamItem(message) {
            requireBytes(message, 0, headerBytes, "stream item header");
            const callId = message.getUint32(4, this.littleEndian);
            const pending = this.pendingCalls.get(callId);
            if (!pending) {
                if (this.abandonedCallIds.has(callId))
                    return;  // sent before C++ read that the stream was left
                throw new Error(`Stream item has unknown call id ${callId}`);
            }
            try {
                if (!pending.item)
                    throw bridgeError(BridgeCode.malformed, `${pending.name} answers with a stream: read it with cppStream`);
                const payloadSize = message.getUint32(8, this.littleEndian);
                requireBytes(message, headerBytes, payloadSize, "stream item payload");
                if (message.getUint8(1) === 0 && payloadSize === 0) {
                    pending.opened = true;  // the answer is a stream, empty or not
                    return;
                }
                if (message.getUint8(1) !== 1)
                    throw bridgeError(BridgeCode.malformed, "A stream item carries one value");
                pending.item(this.singleValue(new DataView(message.buffer, message.byteOffset + headerBytes, payloadSize), payloadSize, "Stream"));
            } catch (error) {
                this.abandonCall(callId, pending);
                pending.reject(error);
            }
        }

        /// Stops waiting for a sent call and tells C++, which stops what computes its answer. Never throws: the caller
        /// settles `pending` next.
        abandonCall(callId, pending) {
            if (this.pendingCalls.get(callId) !== pending)
                return false;
            this.pendingCalls.delete(callId);
            this.abandonedCallIds.add(callId);
            try {
                this.sendCancel(callId);
            } catch (error) {
                console.error("[WebFront cancel]", error);
            }
            return true;
        }

        /// Settles a pending call with the value, the exception or the absence of value that a return message carries.
        settleReturn(pending, message) {
            const count = message.getUint8(1);
            const payloadSize = message.getUint32(8, this.littleEndian);
            requireBytes(message, headerBytes, payloadSize, "function return payload");
            const payload = new DataView(message.buffer, message.byteOffset + headerBytes, payloadSize);

            if (this.carriesException(count, payloadSize, payload)) {
                pending.reject(this.singleValue(payload, payloadSize, "Exception"));
                return;
            }
            if (count === 0) {
                if (payloadSize !== 0)
                    throw new Error("Void return contains payload data");
                pending.resolve(undefined);
                return;
            }
            if (count !== 1)
                throw new Error("Function return must contain zero or one value");
            pending.resolve(this.singleValue(payload, payloadSize, "Function"));
        }

        carriesException(count, payloadSize, payload) {
            if (count !== 1 || payloadSize === 0) return false;
            return payload.getUint8(0) === ParamType.exception;
        }

        /// Decodes exactly one value and rejects any bytes left over after it.
        singleValue(payload, payloadSize, what) {
            const [values, consumed] = this.decodeParameters(1, payload);
            if (consumed !== payloadSize)
                throw new Error(`${what} return contains trailing payload data`);
            return values[0];
        }

        /// Decodes `count` consecutive values; returns them with the bytes consumed, and records their shapes in `shapes` when given.
        decodeParameters(count, view, offset = 0, shapes = null) {
            const values = [];
            let cursor = offset;
            for (let index = 0; index < count; ++index) {
                requireBytes(view, cursor, 1, "parameter type");
                const {value, bytes, shape} = this.decodeValue(view.getUint8(cursor), view, cursor);
                values.push(value);
                if (shapes)
                    shapes.push(shape);
                cursor += bytes;
            }
            return [values, cursor - offset];
        }

        /// Decodes the single value starting at 'offset', returning it alongside the byte count it consumed.
        decodeValue(type, view, offset) {
            const decoder = valueDecoders.get(type);
            if (!decoder)
                throw new TypeError(`Unsupported parameter type ${type}`);
            const decoded = decoder(this, type, view, offset);
            decoded.shape ??= wireShape(type);
            return decoded;
        }

        decodeNumber(view, offset) {
            requireBytes(view, offset, 9, "number");
            return {value: view.getFloat64(offset + 1, this.littleEndian), bytes: 9};
        }

        /// Decodes a smallString, string or longString.
        decodeString(type, view, offset) {
            const sizeBytes = type === ParamType.smallString ? 1 : type === ParamType.longString ? 4 : 2;
            requireBytes(view, offset + 1, sizeBytes, "string length");
            const length = sizeBytes === 1 ? view.getUint8(offset + 1)
                : sizeBytes === 2 ? view.getUint16(offset + 1, this.littleEndian) : view.getUint32(offset + 1, this.littleEndian);
            const payload = offset + 1 + sizeBytes;
            requireBytes(view, payload, length, "string payload");
            const bytes = new Uint8Array(view.buffer, view.byteOffset + payload, length);
            return {value: new TextDecoder("utf-8").decode(bytes), bytes: 1 + sizeBytes + length};
        }

        /// An exception is a 1-byte code size, the code, a 16-bit message size and the message. It decodes to an Error with
        /// `code`, which a settled call rejects with.
        decodeException(view, offset) {
            requireBytes(view, offset + 1, 1, "exception code size");
            const codeSize = view.getUint8(offset + 1);
            requireBytes(view, offset + 2, codeSize + 2, "exception code");
            const code = new TextDecoder("utf-8").decode(new Uint8Array(view.buffer, view.byteOffset + offset + 2, codeSize));
            const messageSize = view.getUint16(offset + 2 + codeSize, this.littleEndian);
            const payload = offset + 4 + codeSize;
            requireBytes(view, payload, messageSize, "exception message");
            const message = new TextDecoder("utf-8").decode(new Uint8Array(view.buffer, view.byteOffset + payload, messageSize));
            return {value: bridgeError(validCode.test(code) ? code : BridgeCode.generic, message), bytes: 4 + codeSize + messageSize};
        }

        decodeTuple(view, offset) {
            requireBytes(view, offset, 2, "tuple header");
            // Inside a list element the nesting is counted while descending, so that a message of thousands of nested tuples
            // is refused at the limit and never exhausts the stack.
            const counted = this.listElementDepth !== undefined;
            if (counted && this.listElementDepth >= maxListTupleDepth)
                throw tooDeep();
            if (counted)
                ++this.listElementDepth;
            try {
                const shapes = [];
                const [tuple, consumed] = this.decodeParameters(view.getUint8(offset + 1), view, offset + 2, shapes);
                return {value: tuple, bytes: 2 + consumed, shape: {k: "(", f: shapes}};
            } finally {
                if (counted)
                    --this.listElementDepth;
            }
        }

        /// A list is a 32-bit count followed by that many values of one shape; the elements arrive as a JavaScript array.
        decodeList(view, offset) {
            requireBytes(view, offset, 5, "list header");
            const count = view.getUint32(offset + 1, this.littleEndian);
            // Every element takes at least one byte: a count the message cannot hold is refused before anything is allocated.
            requireBytes(view, offset + 5, count, "list elements");
            const values = [];
            let cursor = offset + 5;
            let listShape = noShape;
            // A list inside a list element is one more level of its nesting; each element of the outermost list counts its own.
            const outerDepth = this.listElementDepth;
            if (outerDepth !== undefined && outerDepth >= maxListTupleDepth)
                throw tooDeep();
            const elementDepth = outerDepth === undefined ? 0 : outerDepth + 1;
            try {
                for (let index = 0; index < count; ++index) {
                    requireBytes(view, cursor, 1, "list element type");
                    if (view.getUint8(cursor) === ParamType.exception)
                        throw new TypeError("A WebFront list element cannot be an exception");
                    this.listElementDepth = elementDepth;
                    const {value, bytes, shape} = this.decodeValue(view.getUint8(cursor), view, cursor);
                    listShape = unifyShapes(listShape, shape);
                    if (!listShape)
                        throw new TypeError("WebFront list elements are not of one type");
                    values.push(value);
                    cursor += bytes;
                }
            } finally {
                this.listElementDepth = outerDepth;
            }
            return {value: values, bytes: cursor - offset, shape: count === 0 ? {k: "["} : {k: "[", e: listShape}};
        }

        /// Resolves the element spec and length prefix for a typed array, whose header is 2 bytes in the
        /// compact smallArrayU8 form and 5 bytes otherwise.
        readTypedArrayHeader(type, view, offset) {
            const small = type === ParamType.smallArrayU8;
            const spec = small ? {...arrayCodes.get(ParamType.arrayU8), constructor: Uint8Array} : arrayCodes.get(type);
            if (!spec)
                throw new TypeError(`Unsupported typed array code ${type}`);
            const headerSize = small ? 2 : 5;
            requireBytes(view, offset, headerSize, "array header");
            const length = small ? view.getUint8(offset + 1) : view.getUint32(offset + 1, this.littleEndian);
            return {spec, headerSize, length};
        }

        decodeTypedArray(type, view, offset) {
            const {spec, headerSize, length} = this.readTypedArrayHeader(type, view, offset);
            const byteLength = length * spec.bytes;
            if (!Number.isSafeInteger(byteLength))
                throw new RangeError("Typed array length is too large");
            requireBytes(view, offset + headerSize, byteLength, "array payload");

            const result = new spec.constructor(length);
            const payload = offset + headerSize;
            for (let index = 0; index < length; ++index)
                result[index] = view[spec.getter](payload + index * spec.bytes, this.littleEndian);
            return {value: result, bytes: headerSize + byteLength};
        }

        /// Marks `items` to be sent as a list: any number of elements of one type (strings, booleans, numbers, typed arrays,
        /// tuples or other lists; `null` where C++ expects a std::optional), which C++ receives as a container. A typed array
        /// carries numbers more compactly. A plain array is a tuple of at most 255 elements of any types; a Set is sent as
        /// the list of its values and a Map as the list of its entries.
        list(items) {
            return new WebFrontList(items);
        }

        /// `options.signal` (an AbortSignal) abandons the calls made through the function, which reject with its reason;
        /// `options.timeout` rejects them with `webfront.timeout` after that many milliseconds (0 never does).
        cppFunction(name, options = {}) {
            return (...args) => this.callCppFunction(name, args, options);
        }

        /// A function whose C++ callback returns a Stream: calling it gives an async iterator, which sends the call at its
        /// first `next()`. Leaving a `for await` loop (`return()`) or aborting `options.signal` stops the C++ producer.
        /// With `options.latest`, a value not read yet is replaced by the next one.
        cppStream(name, options = {}) {
            return (...args) => this.openStream(name, args, options);
        }

        openStream(name, args, {signal, latest = false}) {
            // A queue in two arrays, as shift() would make draining a long backlog quadratic: values arrive in `arrived` and
            // are read from the end of `reading`, which is `arrived` reversed.
            let arrived = [], reading = [];
            const readers = [];
            const buffered = () => reading.length + arrived.length;
            const drop = () => { arrived.length = 0; reading.length = 0; };
            const take = () => {
                if (!reading.length)
                    [reading, arrived] = [arrived.reverse(), reading];
                return reading.pop();
            };
            let started = false, ended = null, closed = false, callId = 0, pending = null;
            const serve = () => {
                // An abort drops what was not read, also once C++ has ended the stream, until the iterator is done.
                if (signal?.aborted && !closed && (buffered() || (ended && !("error" in ended)))) {
                    drop();
                    ended = {error: signal.reason};
                }
                while (readers.length && (buffered() || ended)) {
                    const reader = readers.shift();
                    if (buffered())
                        reader.resolve({value: take(), done: false});
                    else if ("error" in ended) {
                        reader.reject(ended.error);
                        ended = {};  // an iterator throws once, then is done
                        closed = true;
                    } else {
                        closed = true;
                        reader.resolve({value: undefined, done: true});
                    }
                }
            };
            const finish = end => { ended ??= end; serve(); };
            const start = () => {
                started = true;
                const item = value => {
                    if (latest)
                        drop();
                    arrived.push(value);
                    serve();
                };
                const sent = (id, call) => { callId = id; pending = call; };
                this.callCppFunction(name, args, {signal, timeout: 0, item, sent}).then(
                    value => finish(value === undefined && (!pending || pending.opened) ? {} : {error: bridgeError(BridgeCode.malformed, `${name} did not answer with a stream`)}),
                    error => {
                        if (signal?.aborted)
                            drop();  // a stream given up: what was not read is dropped
                        finish({error});
                    });
            };
            return {
                next: () => new Promise((resolve, reject) => {
                    if (!started && !ended)
                        start();
                    readers.push({resolve, reject});
                    serve();
                }),
                return: value => {
                    drop();
                    ended = {};  // also over a failure not read yet
                    closed = true;
                    serve();
                    if (pending && this.abandonCall(callId, pending))
                        pending.resolve(undefined);  // releases its listeners
                    return Promise.resolve({value, done: true});
                },
                [Symbol.asyncIterator]() { return this; },
            };
        }

        callCppFunction(name, args, {signal, timeout = this.defaultTimeout, item, sent} = {}) {
            return new Promise((resolve, reject) => {
                if (this.probe)
                    [resolve, reject] = this.probe.call(name, resolve, reject);
                let callId = 0;
                try {
                    if (this.state !== "linked")
                        throw bridgeError(BridgeCode.disconnected, "WebFront bridge is not connected");
                    if (signal?.aborted)
                        throw signal.reason;
                    if (!(timeout >= 0 && timeout <= 0x7fffffff))
                        throw new RangeError("A call timeout is a number of milliseconds from 0 to 2147483647");
                    const values = [name, ...args];
                    if (values.length > 255)
                        throw new RangeError("A function call cannot contain more than 255 top-level values");
                    const payloadSize = values.reduce((size, value) => size + this.parameterSize(value), 0);
                    this.checkMessageSize(payloadSize);
                    const buffer = new ArrayBuffer(headerBytes + payloadSize);
                    const view = new DataView(buffer);
                    callId = this.allocateCallId();
                    view.setUint8(0, Command.callFunction);
                    view.setUint8(1, values.length);
                    view.setUint32(4, callId, this.littleEndian);
                    view.setUint32(8, payloadSize, this.littleEndian);
                    let cursor = headerBytes;
                    for (const value of values)
                        cursor += this.encodeParameter(value, view, cursor);
                    const pending = {resolve, reject, name};
                    if (item)
                        pending.item = item;
                    this.pendingCalls.set(callId, pending);
                    sent?.(callId, pending);
                    this.socket.send(buffer);
                    if (signal || timeout > 0)
                        this.boundCall(callId, pending, signal, timeout);
                } catch (error) {
                    if (callId !== 0)
                        this.pendingCalls.delete(callId);
                    reject(error);
                }
            });
        }

        /// Abandons a sent call when its signal aborts or its delay passes, whichever comes before its answer.
        boundCall(callId, pending, signal, timeout) {
            const {resolve, reject} = pending;
            let timer;
            const release = () => {
                clearTimeout(timer);
                signal?.removeEventListener("abort", aborted);
            };
            const abandon = (reason, outcome) => {
                if (this.abandonCall(callId, pending))
                    pending.reject(reason, outcome);  // an inspector tells an expired call from a cancelled one
            };
            const aborted = () => abandon(signal.reason, "cancelled");
            pending.resolve = value => { release(); resolve(value); };
            pending.reject = (error, outcome) => { release(); reject(error, outcome); };
            signal?.addEventListener("abort", aborted, {once: true});
            if (timeout > 0)
                timer = setTimeout(() => abandon(bridgeError(BridgeCode.timeout, `The call to ${pending.name} timed out after ${timeout} ms`), "expired"), timeout);
            if (signal?.aborted)
                aborted();  // aborted while the arguments were encoded, before the listener was there
        }

        /// Best effort: a connection that is closing stops the C++ work by itself.
        sendCancel(callId) {
            if (this.socket.readyState !== WebSocket.OPEN)
                return;
            const buffer = new ArrayBuffer(headerBytes);
            const view = new DataView(buffer);
            view.setUint8(0, Command.cancelCall);
            view.setUint32(4, callId, this.littleEndian);
            this.socket.send(buffer);
        }

        /// Refuses a message the C++ side would close the connection for: the header and the payload together.
        checkMessageSize(payloadSize) {
            if (headerBytes + payloadSize > this.maxMessageBytes)
                throw new RangeError(`WebFront message of ${headerBytes + payloadSize} bytes exceeds the maximum of ${this.maxMessageBytes} bytes`);
        }

        allocateCallId() {
            for (let attempts = 0; attempts < lastCallId; ++attempts) {
                const candidate = this.nextCallId;
                this.nextCallId = this.nextCallId === lastCallId ? 1 : this.nextCallId + 1;
                if (!this.pendingCalls.has(candidate) && !this.abandonedCallIds.has(candidate))
                    return candidate;
            }
            throw new Error("Too many outstanding WebFront calls");
        }

        sendFunctionReturn(callId, value) {
            const values = value === undefined ? [] : [value];
            const payloadSize = values.reduce((size, item) => size + this.parameterSize(item), 0);
            this.checkMessageSize(payloadSize);
            const buffer = new ArrayBuffer(headerBytes + payloadSize);
            const view = new DataView(buffer);
            view.setUint8(0, Command.functionReturn);
            view.setUint8(1, values.length);
            view.setUint32(4, callId, this.littleEndian);
            view.setUint32(8, payloadSize, this.littleEndian);
            let cursor = headerBytes;
            for (const item of values)
                cursor += this.encodeParameter(item, view, cursor);
            this.socket.send(buffer);
        }

        /// Rejects the C++ call `callId` with the message and the code of `error` (the generic code when it has none or a reserved one).
        sendFunctionError(callId, error) {
            const message = exceptionText(error);
            const code = new TextEncoder().encode(exceptionCode(error));
            const whole = new TextEncoder().encode(message);
            // A message longer than the 16-bit length, or than what the maximum message size leaves after the header, the
            // code and the two sizes, is cut before the first UTF-8 character that would not fit whole.
            const room = Math.max(0, this.maxMessageBytes - headerBytes - 4 - code.length);
            let cut = Math.min(whole.length, 65535, room);
            while (cut > 0 && cut < whole.length && (whole[cut] & 0xc0) === 0x80)
                --cut;
            const bytes = whole.subarray(0, cut);
            const buffer = new ArrayBuffer(headerBytes + 4 + code.length + bytes.length);
            const view = new DataView(buffer);
            view.setUint8(0, Command.functionReturn);
            view.setUint8(1, 1);
            view.setUint32(4, callId, this.littleEndian);
            view.setUint32(8, 4 + code.length + bytes.length, this.littleEndian);
            view.setUint8(headerBytes, ParamType.exception);
            view.setUint8(headerBytes + 1, code.length);
            new Uint8Array(buffer, headerBytes + 2).set(code);
            view.setUint16(headerBytes + 2 + code.length, bytes.length, this.littleEndian);
            new Uint8Array(buffer, headerBytes + 4 + code.length).set(bytes);
            this.socket.send(buffer);
        }

        parameterSize(value) {
            if (value === null || value === undefined)
                return 1;
            switch (typeof value) {
            case "boolean":
                return 1;
            case "number":
                return 9;
            case "string":
                return this.stringParameterSize(value);
            case "object":
                return this.objectParameterSize(value);
            }
            throw new TypeError(`Unsupported WebFront parameter type '${typeof value}'`);
        }

        /// The encoded size of a string: its header and its UTF-8 bytes.
        stringParameterSize(value) {
            const length = new TextEncoder().encode(value).length;
            return stringHeaderSize(length) + length;
        }

        /// The encoded size of a list, tuple or typed array.
        objectParameterSize(value) {
            const list = asList(value);
            if (list)
                return this.listParameterSize(list);
            if (Array.isArray(value))
                return this.tupleParameterSize(value);
            if (isTypedArray(value))
                return this.typedArrayParameterSize(value);
            throw new TypeError(`Unsupported WebFront parameter type '${typeof value}'`);
        }

        /// The shape, as the decoder computes it, of a value about to be encoded as a list element at `depth` levels of nesting.
        valueShape(value, depth = 0) {
            if (value === null || value === undefined)
                return noShape;
            switch (typeof value) {
            case "boolean":
                return {k: "b"};
            case "number":
                return {k: "n"};
            case "string":
                return {k: "s"};
            }
            const list = asList(value);
            if (list) {
                // Counted while descending: a nesting thousands deep is refused at the limit, not after exhausting the stack.
                if (depth >= maxListTupleDepth)
                    throw tooDeep();
                return this.listShape(list, depth + 1);
            }
            if (Array.isArray(value)) {
                if (depth >= maxListTupleDepth)
                    throw tooDeep();
                return {k: "(", f: value.map(element => this.valueShape(element, depth + 1))};
            }
            if (isTypedArray(value) && arrayTypes.has(value.constructor))
                return {k: "a", c: arrayTypes.get(value.constructor).code};
            throw new TypeError(`Unsupported WebFront parameter type '${typeof value}'`);
        }

        /// The shape of a list whose elements are at `depth` levels of nesting, after checking that they agree.
        listShape(list, depth = 0) {
            let shape = noShape;
            for (const item of list.items) {
                shape = unifyShapes(shape, this.valueShape(item, depth));
                if (!shape)
                    throw new TypeError("WebFront list elements are not of one type");
            }
            return list.items.length === 0 ? {k: "["} : {k: "[", e: shape};
        }

        /// The encoded size of a list, after checking that its elements have shapes that agree.
        listParameterSize(list) {
            if (list.items.length > 0xffffffff)
                throw new RangeError("WebFront lists cannot exceed 4294967295 elements");
            this.listShape(list);
            return 5 + list.items.reduce((size, item) => size + this.parameterSize(item), 0);
        }

        tupleParameterSize(value) {
            if (value.length > 255)
                throw new RangeError("WebFront tuples cannot exceed 255 elements");
            return 2 + value.reduce((size, element) => size + this.parameterSize(element), 0);
        }

        typedArrayParameterSize(value) {
            if (!arrayTypes.has(value.constructor))
                throw new TypeError(`Unsupported typed array ${value.constructor.name}`);
            if (value.length > 0xffffffff)
                throw new RangeError("Typed arrays cannot exceed 4294967295 elements");
            return typedArrayHeaderSize(value) + value.byteLength;
        }

        encodeParameter(value, view, offset) {
            if (value === null || value === undefined) {
                view.setUint8(offset, ParamType.undefined);
                return 1;
            }
            switch (typeof value) {
            case "boolean":
                view.setUint8(offset, value ? ParamType.booleanTrue : ParamType.booleanFalse);
                return 1;
            case "number":
                view.setUint8(offset, ParamType.number);
                view.setFloat64(offset + 1, value, this.littleEndian);
                return 9;
            case "string":
                return this.encodeString(value, view, offset);
            case "object":
                return this.encodeObject(value, view, offset);
            }
            throw new TypeError(`Unsupported WebFront parameter type '${typeof value}'`);
        }

        /// Writes a string with the smallest header its UTF-8 length allows and returns the bytes written.
        encodeString(value, view, offset) {
            const bytes = new TextEncoder().encode(value);
            const headerSize = stringHeaderSize(bytes.length);
            if (headerSize === 2) {
                view.setUint8(offset, ParamType.smallString);
                view.setUint8(offset + 1, bytes.length);
            } else if (headerSize === 3) {
                view.setUint8(offset, ParamType.string);
                view.setUint16(offset + 1, bytes.length, this.littleEndian);
            } else {
                view.setUint8(offset, ParamType.longString);
                view.setUint32(offset + 1, bytes.length, this.littleEndian);
            }
            new Uint8Array(view.buffer, view.byteOffset + offset + headerSize, bytes.length).set(bytes);
            return headerSize + bytes.length;
        }

        /// Writes a list, tuple or typed array and returns the bytes written.
        encodeObject(value, view, offset) {
            const list = asList(value);
            if (list)
                return this.encodeList(list, view, offset);
            if (Array.isArray(value))
                return this.encodeTuple(value, view, offset);
            if (isTypedArray(value))
                return this.encodeTypedArray(value, view, offset);
            throw new TypeError(`Unsupported WebFront parameter type '${typeof value}'`);
        }

        /// Writes a list at `offset` and returns the bytes written.
        encodeList(list, view, offset) {
            view.setUint8(offset, ParamType.list);
            view.setUint32(offset + 1, list.items.length, this.littleEndian);
            let written = 5;
            for (const item of list.items)
                written += this.encodeParameter(item, view, offset + written);
            return written;
        }

        encodeTuple(value, view, offset) {
            view.setUint8(offset, ParamType.tuple);
            view.setUint8(offset + 1, value.length);
            let written = 2;
            for (const element of value)
                written += this.encodeParameter(element, view, offset + written);
            return written;
        }

        encodeTypedArray(value, view, offset) {
            const spec = arrayTypes.get(value.constructor);
            if (!spec)
                throw new TypeError(`Unsupported typed array ${value.constructor.name}`);
            const headerSize = typedArrayHeaderSize(value);
            view.setUint8(offset, headerSize === 2 ? ParamType.smallArrayU8 : spec.code);
            if (headerSize === 2)
                view.setUint8(offset + 1, value.length);
            else
                view.setUint32(offset + 1, value.length, this.littleEndian);
            for (let index = 0; index < value.length; ++index)
                view[spec.setter](offset + headerSize + index * spec.bytes, value[index], this.littleEndian);
            return headerSize + value.byteLength;
        }
    }

    // Exposed (beyond the default `webFront` singleton) so tests can construct additional bridges
    // pointed at a different URL, e.g. to exercise the initial-connection-failure path.
    global.WebFrontBridge = WebFrontBridge;
    global.webFront = new WebFrontBridge();
})(globalThis);
