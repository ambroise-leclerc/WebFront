import './react-specs.mjs';
import './pty-specs.mjs';
import './host-loop-specs.mjs';
import './services-specs.mjs';
import './fallback-specs.mjs';
import './dom-document-specs.mjs';
import './forms-specs.mjs';
import './content-policy-specs.mjs';
import './dom-specs.mjs';
import './spaces-specs.mjs';
import './inspector-specs.mjs';
import './bridge-state-specs.mjs';
import { importedValue } from './module-fixture.mjs';
import './async-diagnostics.js';

// The page of the application is covered by the lifecycle cases (path-encoding): these specs run in the frame of wf test.
describe('Frontend page URL', () => {
    it('serves a filename containing a literal plus through the C++ URL builder', async () => {
        const url = await webFront.cppFunction('plusPageUrl')();
        expect(new URL(url).pathname).toBe('/a%2Bb.html');
        const response = await fetch(url);
        expect(response.ok).toBeTrue();
        expect(await response.text()).toContain('<title>Plus in a path</title>');
    });
    it('injects a C++ script when the handshake completes before the body exists', () => {
        const body = document.body;
        const text = new TextEncoder().encode('globalThis.earlyInjectedScript = true;');
        const packet = new DataView(new ArrayBuffer(4 + text.length));
        packet.setUint8(0, 2); // TextCommand
        packet.setUint8(1, 1); // injectScript
        packet.setUint16(2, text.length);
        new Uint8Array(packet.buffer, 4).set(text);
        try {
            body.remove();
            expect(document.body).toBeNull();
            expect(() => webFront.handleTextCommand(packet)).not.toThrow();
            expect(globalThis.earlyInjectedScript).toBeTrue();
        } finally {
            document.documentElement.append(body);
            delete globalThis.earlyInjectedScript;
        }
    });
    it('runs in the frame of the test runner, served from the origin of the application', () => {
        expect(location.hostname).toBe('127.0.0.1');
        expect(window.parent).not.toBe(window);
    });
});

const cppToken = 'cpp-to-js-token';
const jsToken = 'js-to-cpp-token';
const status = document.body.appendChild(document.createElement('p'));
status.textContent = 'Waiting for the C++/JavaScript bridge…';

const browserReadyTimeoutMs = 10000;

async function notifyBrowserReady() {
    const deadline = Date.now() + browserReadyTimeoutMs;
    for (;;) {
        try {
            await webFront.cppFunction('browserReady')();
            return;
        } catch (error) {
            if (!(error instanceof Error) || error.message !== 'WebFront bridge is not connected')
                throw error;
            if (Date.now() >= deadline)
                throw new Error(`notifyBrowserReady() timed out after ${browserReadyTimeoutMs}ms waiting for the WebFront bridge to connect`);
            await new Promise(resolve => setTimeout(resolve, 10));
        }
    }
}

let resolveCppCall;
const cppCall = new Promise((resolve) => {
    resolveCppCall = resolve;
});

let resolveCppArraysCall;
const cppArraysCall = new Promise((resolve) => {
    resolveCppArraysCall = resolve;
});

let resolveCallerCall;
const callerCall = new Promise((resolve) => {
    resolveCallerCall = resolve;
});

let resolveBroadcast;
const broadcastCall = new Promise((resolve) => {
    resolveBroadcast = resolve;
});

let resolveCppResult;
const cppResultCall = new Promise((resolve) => {
    resolveCppResult = resolve;
});

let finishSenderChecks;
const senderChecks = new Promise(resolve => { finishSenderChecks = resolve; });
let senderStarted;
const senderSlowStarted = new Promise(resolve => { senderStarted = resolve; });
let senderStopped;
const senderCancelled = new Promise(resolve => { senderStopped = resolve; });
let finishSlowSender;

let finishListChecks;
const listChecks = new Promise(resolve => { finishListChecks = resolve; });

let finishContainerChecks;
const containerChecks = new Promise(resolve => { finishContainerChecks = resolve; });

let finishErrorChecks;
const errorChecks = new Promise(resolve => { finishErrorChecks = resolve; });

let finishBitsetChecks;
const bitsetChecks = new Promise(resolve => { finishBitsetChecks = resolve; });

let finishBitsetFutureChecks;
const bitsetFutureChecks = new Promise(resolve => { finishBitsetFutureChecks = resolve; });

function isPackedBitset(value, expected) {
    if (!(value instanceof Uint8Array)) return false;
    if (value.length !== expected.length) return false;
    return expected.every((byte, index) => value[index] === byte);
}

globalThis.webfrontTests = {
    bitsetEcho(value, delayed = false) {
        if (!isPackedBitset(value, [0x81, 1]))
            throw new Error('Incorrect C++ packed bitset');
        return delayed ? new Promise(resolve => setTimeout(() => resolve(value), 50)) : value;
    },
    bitsetBad(kind, delayed = false) {
        const value = [new Uint8Array([0, 2]), new Uint8Array(1), new Int8Array(2)][kind];
        // Deliberately reply out of dispatch order while the future worker is waiting.
        return delayed ? new Promise(resolve => setTimeout(() => resolve(value), (3 - kind) * 20)) : value;
    },
    bitsetChecksFinished(passed) { finishBitsetChecks(passed); },
    bitsetFutureChecksFinished(passed) { finishBitsetFutureChecks(passed); },
    listEcho(value) {
        if (!Array.isArray(value)) throw new Error('A C++ list must arrive as an array');
        return globalThis.webFront.list(value);
    },
    recordsEcho(value) {
        if (!Array.isArray(value) || !value.every(Array.isArray)) throw new Error('A C++ list of tuples must arrive as an array of arrays');
        if (!(value[0][3] instanceof Uint8Array)) throw new Error('A record field must keep its typed array');
        return globalThis.webFront.list(value);
    },
    heterogeneousList() { return globalThis.webFront.list(['text', 1]); },
    rejectWithCode(code) {
        return Promise.reject(Object.assign(new Error(`failure ${code}`), {code}));
    },
    rejectLong() { return Promise.reject(Object.assign(new Error('\u00e9'.repeat(40000)), {code: 'long'})); },
    errorChecksFinished(passed) { finishErrorChecks(passed); },
    listChecksFinished(passed) { finishListChecks(passed); },
    seriesEcho(value) {
        // A std::map arrives as the list of its entries, each a tuple of its key and of the list it maps to.
        if (!Array.isArray(value) || !value.every(entry => Array.isArray(entry) && entry.length === 2 && Array.isArray(entry[1])))
            throw new Error('A C++ map must arrive as an array of [key, value] entries');
        if (value[0][1][1] !== null) throw new Error('An empty std::optional must arrive as null');
        return new Map(value.map(([key, samples]) => [key, globalThis.webFront.list(samples)]));
    },
    setEcho(value) {
        if (!Array.isArray(value)) throw new Error('A C++ set must arrive as an array');
        return new Set(value);
    },
    nullValue() { return null; },
    duplicateKeys() { return globalThis.webFront.list(['twice', 'twice']); },
    containerChecksFinished(passed) { finishContainerChecks(passed); },
    senderValue(value) { return Promise.resolve(`sender:${value}`); },
    senderVoid() {},
    senderThrows() { return Promise.reject(new Error('sender browser failure')); },
    senderChecksFinished(passed) { finishSenderChecks(passed); },
    senderSlow() {
        senderStarted();
        return new Promise(resolve => { finishSlowSender = resolve; });
    },
    senderWasCancelled() { senderStopped(); },
    receiveFromCpp(token) {
        status.textContent = `C++ called served JavaScript with: ${token}`;
        resolveCppCall(token);
    },

    receiveArraysFromCpp(...arrays) {
        resolveCppArraysCall(arrays);
    },

    receiveFromCaller(token) {
        resolveCallerCall(token);
    },

    receiveBroadcast(token, number) {
        resolveBroadcast([token, number]);
    },

    returnToCpp(value) {
        const result = `js-result:${value}`;
        resolveCppResult(result);
        return result;
    }
};

describe('WebFront browser integration', () => {
    it('supports packed bitsets in C++ future and sender calls and rejects malformed returns', async () => {
        await expectAsync(bitsetChecks).toBeResolvedTo(true);
        await expectAsync(bitsetFutureChecks).toBeResolvedTo(true);
    });

    it('exchanges bitset callback arguments/results as Uint8Array including tuples and empty grids', async () => {
        const echo = webFront.cppFunction('bitsetEcho');
        const result = await echo(new Uint8Array([0x81, 1]));
        expect(result instanceof Uint8Array).toBeTrue();
        expect(Array.from(result)).toEqual([0x81, 1]);
        expect(Array.from(await webFront.cppFunction('bitsetEmpty')(new Uint8Array()))).toEqual([]);
        const grid = new Uint8Array(128); grid[0] = 1; grid[127] = 128;
        expect(Array.from(await webFront.cppFunction('bitsetGrid')(grid))).toEqual(Array.from(grid));
        const tuple = await webFront.cppFunction('bitsetTuple')([result, 42]);
        expect(Array.from(tuple[0])).toEqual([0x81, 1]); expect(tuple[1]).toBe(42);
        for (const value of [new Uint8Array([0, 2]), new Uint8Array(1), new Uint8Array(3), new Int8Array(2), '01'])
            await expectAsync(echo(value)).toBeRejected();
    });

    it('exchanges lists with C++ futures and senders, and refuses a heterogeneous one', async () => {
        await expectAsync(listChecks).toBeResolvedTo(true);
    });

    it('receives lists of strings and of records from C++ callbacks', async () => {
        expect(await webFront.cppFunction('listFromCpp')(0)).toEqual([]);
        const many = await webFront.cppFunction('listFromCpp')(3000);
        expect(many.length).toBe(3000);
        expect(many[0]).toBe('entry-0');
        expect(many[2999]).toBe('entry-2999');
        expect(await webFront.cppFunction('pageFromCpp')()).toEqual([['a', 'b'], 'cursor']);
        // The headers of the elements share the policy's 32 KiB buffer: a longer list is rejected explicitly, not truncated.
        const tooMany = await webFront.cppFunction('listFromCpp')(100000).then(() => null, error => error);
        expect(tooMany.message).toMatch(/encode buffer overflow/);
    });

    it('sends lists to C++ as marked lists, and short plain arrays as tuples C++ also accepts', async () => {
        const echo = webFront.cppFunction('listEcho');
        expect(await echo(webFront.list(['one', '', 'x'.repeat(70000)]))).toEqual(['one', '', 'x'.repeat(70000)]);
        expect(await echo(webFront.list([]))).toEqual([]);
        expect(await echo(['plain', 'array'])).toEqual(['plain', 'array']);
        const big = Array.from({length: 300}, (_, index) => `item-${index}`);
        expect(await echo(webFront.list(big))).toEqual(big);
        const records = [['a.txt', 12.5, true, new Uint8Array([1, 2, 3])], ['b', 0, false, new Uint8Array(300)]];
        const echoed = await webFront.cppFunction('recordsEcho')(webFront.list(records));
        expect(echoed.map(record => record.slice(0, 3))).toEqual([['a.txt', 12.5, true], ['b', 0, false]]);
        expect(Array.from(echoed[0][3])).toEqual([1, 2, 3]);
        expect(echoed[1][3].length).toBe(300);
    });

    it('accepts tuples nested 32 deep in a list element, in both codecs, and refuses 33', async () => {
        const nest = levels => { let value = 'x'; for (let level = 0; level < levels; ++level) value = [value]; return value; };
        // The whole value comes back: the final string and the nesting, not only its depth.
        expect(await webFront.cppFunction('deepEcho')(webFront.list([nest(32)]))).toEqual([nest(32)]);
        await expectAsync(webFront.cppFunction('deepEcho')(webFront.list([nest(33)])))
            .toBeRejectedWithError(TypeError, /at most 32 deep/);
        await expectAsync(webFront.cppFunction('listEcho')(webFront.list(['still works']))).toBeResolvedTo(['still works']);
    });

    it('refuses absurdly deep tuples in a list element at the limit, on sending and on receiving, without exhausting the stack', async () => {
        // Sending: 200,000 nested arrays are refused at depth 33, long before the recursion could overflow.
        const nest = levels => { let value = 'x'; for (let level = 0; level < levels; ++level) value = [value]; return value; };
        await expectAsync(webFront.cppFunction('deepEcho')(webFront.list([nest(200000)])))
            .toBeRejectedWithError(TypeError, /at most 32 deep/);
        // Receiving: a list whose one element is 200,000 one-field tuples (2 bytes of header each) around a boolean.
        const levels = 200000;
        const bytes = new Uint8Array(5 + 2 * levels + 1);
        const view = new DataView(bytes.buffer);
        view.setUint8(0, 20);                                // list
        view.setUint32(1, 1, webFront.littleEndian);         // one element
        for (let level = 0; level < levels; ++level) { bytes[5 + 2 * level] = 18; bytes[6 + 2 * level] = 1; }  // tuple of one field
        bytes[5 + 2 * levels] = 1;                           // booleanTrue
        expect(() => webFront.decodeParameters(1, view)).toThrowError(TypeError, /at most 32 deep/);
        expect(webFront.listElementDepth).toBeUndefined();   // the counter is restored whatever happened
        await expectAsync(webFront.cppFunction('listEcho')(webFront.list(['still works']))).toBeResolvedTo(['still works']);
    });

    it('refuses to send a heterogeneous list, and C++ refuses a wrong element type', async () => {
        const echo = webFront.cppFunction('listEcho');
        await expectAsync(echo(webFront.list(['text', new Uint8Array(1)]))).toBeRejectedWithError(TypeError, /not of one type/);
        await expectAsync(echo(webFront.list([webFront.list(['a']), webFront.list([1])]))).toBeRejectedWithError(TypeError, /not of one type/);
        await expectAsync(echo(webFront.list([['a', 1], ['b', 'c']]))).toBeRejectedWithError(TypeError, /not of one type/);
        // A well-formed list of another element type than the callback's is refused by C++.
        await expectAsync(echo(webFront.list([webFront.list(['a'])]))).toBeRejectedWithError(/wrong parameter type|Wrong parameter type/i);
        await expectAsync(echo(webFront.list([1, 2]))).toBeRejectedWithError(/wrong parameter type|Wrong parameter type/i);
        await expectAsync(echo(webFront.list([[1, 2], [3, 4]]))).toBeRejectedWithError(/wrong parameter type|Wrong parameter type/i);
        await expectAsync(echo(webFront.list(['still', 'works']))).toBeResolvedTo(['still', 'works']);
    });

    it('exchanges standard containers with C++ senders: a map of lists of optionals, a set, an absent value', async () => {
        await expectAsync(containerChecks).toBeResolvedTo(true);
    });

    it('sends a Map, nested lists and null to C++ containers and receives them back', async () => {
        const series = new Map([['a', webFront.list([1.5, null, -3])], ['b', webFront.list([])]]);
        expect(await webFront.cppFunction('seriesEcho')(series)).toEqual([['a', [1.5, null, -3]], ['b', []]]);
        expect(await webFront.cppFunction('seriesEcho')(new Map())).toEqual([]);
        const table = webFront.list([webFront.list(['a', 'b']), webFront.list([]), webFront.list(['c'])]);
        expect(await webFront.cppFunction('tableEcho')(table)).toEqual([['a', 'b'], [], ['c']]);
        // A std::map keeps one value per key and sorts its keys.
        const sorted = await webFront.cppFunction('seriesEcho')(new Map([['z', webFront.list([1])], ['m', webFront.list([null])]]));
        expect(sorted.map(([key]) => key)).toEqual(['m', 'z']);
        await expectAsync(webFront.cppFunction('seriesEcho')(webFront.list([['k', webFront.list([1])], ['k', webFront.list([2])]])))
            .toBeRejectedWithError(/key occurs twice/);
        expect(await webFront.cppFunction('multimapEcho')(webFront.list([[1, 'a'], [1, 'b'], [0, 'c']]))).toEqual([[0, 'c'], [1, 'a'], [1, 'b']]);
    });

    it('sends a Set, numbers and booleans to C++ sets, deques and vectors of bool', async () => {
        expect(await webFront.cppFunction('setEcho')(new Set(['b', 'a', 'b']))).toEqual(['a', 'b']);
        await expectAsync(webFront.cppFunction('setEcho')(webFront.list(['a', 'a']))).toBeRejectedWithError(/key occurs twice/);
        // A container of numbers comes back as a typed array, and accepts a typed array or a list of numbers.
        const typed = await webFront.cppFunction('dequeEcho')(new Int32Array([3, -1, 2]));
        expect(typed).toBeInstanceOf(Int32Array);
        expect(Array.from(typed)).toEqual([3, -1, 2]);
        expect(Array.from(await webFront.cppFunction('dequeEcho')(webFront.list([3, -1, 2])))).toEqual([3, -1, 2]);
        expect(Array.from(await webFront.cppFunction('dequeEcho')([7, 8]))).toEqual([7, 8]);
        await expectAsync(webFront.cppFunction('dequeEcho')(new Float64Array([1]))).toBeRejected();
        expect(await webFront.cppFunction('flagsEcho')(webFront.list([true, false, true]))).toEqual([true, false, true]);
        expect(Array.from(await webFront.cppFunction('priorityFromCpp')())).toEqual([9, 4, 2]);
    });

    it('exchanges optionals, variants and expected values with C++', async () => {
        expect(await webFront.cppFunction('optionalEcho')('here')).toBe('here');
        expect(await webFront.cppFunction('optionalEcho')(null)).toBeNull();
        expect(await webFront.cppFunction('optionalEcho')(undefined)).toBeNull();
        // A value that is not optional refuses null.
        await expectAsync(webFront.cppFunction('listEcho')(null)).toBeRejected();
        // A std::variant is the index of its alternative and its value.
        expect(await webFront.cppFunction('choiceEcho')([1, 2.5])).toEqual([1, 2.5]);
        expect(await webFront.cppFunction('choiceEcho')([2, 'text'])).toEqual([2, 'text']);
        expect(await webFront.cppFunction('choiceEcho')([0, null])).toEqual([0, null]);
        await expectAsync(webFront.cppFunction('choiceEcho')([3, 1])).toBeRejectedWithError(/out of range/);
        await expectAsync(webFront.cppFunction('choiceEcho')([1, 'text'])).toBeRejected();
        // A std::expected tells its value from its error by its first field.
        const [ok, value] = await webFront.cppFunction('expectedFromCpp')(true);
        expect(ok).toBeTrue();
        expect(Array.from(value)).toEqual([1, 2, 3]);
        expect(await webFront.cppFunction('expectedFromCpp')(false)).toEqual([false, 'refused']);
    });

    it('exchanges a named C++ structure as the tuple of its fields, and C++ enforces its bounds', async () => {
        const settings = [7, 'demo', true, [1.5, -2], webFront.list([[0, 0], [3, 4]]), new Map([['a', 1], ['b', 2]]), null];
        expect(await webFront.cppFunction('settingsEcho')(settings))
            .toEqual([7, 'demo', true, [1.5, -2], [[0, 0], [3, 4]], [['a', 1], ['b', 2]], null]);
        const withNote = [1, '', false, [0, 0], webFront.list([]), new Map(), 'note'];
        expect(await webFront.cppFunction('settingsEcho')(withNote)).toEqual([1, '', false, [0, 0], [], [], 'note']);
        await expectAsync(webFront.cppFunction('settingsEcho')([11, 'demo', true, [0, 0], webFront.list([]), new Map(), null]))
            .toBeRejectedWithError(/speed of Settings is outside its bounds/);
        await expectAsync(webFront.cppFunction('settingsEcho')([7, 'demo', true])).toBeRejectedWithError(/Settings has 7 fields but 3 were given/);
        expect(await webFront.cppFunction('pointsFromCpp')()).toEqual([[1, 2], [3, -4]]);
    });

    it('decodes nested lists up to the shared depth and unifies the shapes of their elements', () => {
        const encode = value => {
            const view = new DataView(new ArrayBuffer(webFront.parameterSize(value)));
            webFront.encodeParameter(value, view, 0);
            return view;
        };
        const back = value => webFront.decodeParameters(1, encode(value))[0][0];
        expect(back(webFront.list([webFront.list([]), webFront.list([['a', null]]), webFront.list([['b', 2]])])))
            .toEqual([[], [['a', null]], [['b', 2]]]);
        expect(back(new Map([['k', new Set([1, 2])]]))).toEqual([['k', [1, 2]]]);
        const nest = levels => { let value = 'x'; for (let level = 0; level < levels; ++level) value = webFront.list([value]); return value; };
        expect(() => encode(nest(33))).not.toThrow();           // the outermost list and 32 levels inside its element
        expect(() => encode(nest(34))).toThrowError(TypeError, /at most 32 deep/);
        expect(() => encode(webFront.list([webFront.list([true]), webFront.list([1])]))).toThrowError(TypeError, /not of one type/);
        expect(webFront.listElementDepth).toBeUndefined();
    });

    it('resumes C++ coroutines with sender values, void completion and exceptions', async () => {
        await expectAsync(senderChecks).toBeResolvedTo(true);
    });

    it('cancels a pending C++ sender and ignores its late JavaScript result', async () => {
        await senderSlowStarted;
        await webFront.cppFunction('cancelBrowserSender')();
        await senderCancelled;
        finishSlowSender('late result');
        await Promise.resolve();
        expect(await webFront.cppFunction('senderCancellationObserved')()).toBeTrue();
    });
    it('loads native ES modules with relative imports', () => {
        expect(importedValue).toBe('relative-module-import-loaded');
    });

    it('allows C++ to call a function defined by a served module', async () => {
        await expectAsync(cppCall).toBeResolvedTo(cppToken);
    });

    it('allows served JavaScript to call a registered C++ function', () => {
        const recordFromJs = webFront.cppFunction('recordFromJs');
        expect(() => recordFromJs(jsToken)).not.toThrow();
    });

    it('delivers a browser frame with a 16-bit extended payload length to C++', () => {
        expect(() => webFront.cppFunction('recordExtendedFrameFromJs')('x'.repeat(126))).not.toThrow();
    });

    it('decodes every C++ numeric array type as the matching JavaScript typed array', async () => {
        const arrays = await cppArraysCall;
        const constructors = [
            Uint8Array, Int8Array, Uint16Array, Int16Array, Uint32Array,
            Int32Array, BigUint64Array, BigInt64Array, Float32Array, Float64Array
        ];
        expect(arrays.map(value => value.constructor)).toEqual(constructors);
        expect(Array.from(arrays[0])).toEqual([0, 255]);
        expect(Array.from(arrays[1])).toEqual([-128, 127]);
        expect(Array.from(arrays[2])).toEqual([0, 65535]);
        expect(Array.from(arrays[3])).toEqual([-32768, 32767]);
        expect(Array.from(arrays[4])).toEqual([0, 4294967295]);
        expect(Array.from(arrays[5])).toEqual([-2147483648, 2147483647]);
        expect(Array.from(arrays[6])).toEqual([0n, 18446744073709551615n]);
        expect(Array.from(arrays[7])).toEqual([-9223372036854775808n, 9223372036854775807n]);
        expect(Array.from(arrays[8])).toEqual([-1.5, 42.25]);
        expect(Array.from(arrays[9])).toEqual([-1.5, 42.25]);
    });

    it('encodes every JavaScript typed array type for an owning C++ callback', () => {
        const recordArrays = webFront.cppFunction('recordArraysFromJs');
        expect(() => recordArrays(
            new Uint8Array([0, 255]),
            new Int8Array([-128, 127]),
            new Uint16Array([0, 65535]),
            new Int16Array([-32768, 32767]),
            new Uint32Array([0, 4294967295]),
            new Int32Array([-2147483648, 2147483647]),
            new BigUint64Array([0n, 18446744073709551615n]),
            new BigInt64Array([-9223372036854775808n, 9223372036854775807n]),
            new Float32Array([-1.5, 42.25]),
            new Float64Array([-1.5, 42.25])
        )).not.toThrow();
    });

    it('keeps ordinary JavaScript arrays as heterogeneous tuples', () => {
        const recordTuple = webFront.cppFunction('recordTupleFromJs');
        expect(() => recordTuple([42, 'tuple'])).not.toThrow();
    });

    it('returns successful C++ calls as promises', async () => {
        await expectAsync(webFront.cppFunction('returnFromCpp')('from-js'))
            .toBeResolvedTo('cpp-result:from-js');
    });

    it('cuts a rejection message to what the maximum message size leaves', async () => {
        const bridge = webFront;
        const limit = bridge.maxMessageBytes;
        const sent = [];
        const send = bridge.socket.send.bind(bridge.socket);
        bridge.socket.send = buffer => { sent.push(buffer.byteLength); };  // captured, not sent: no C++ call is waiting
        try {
            bridge.maxMessageBytes = 100;
            bridge.sendFunctionError(0, Object.assign(new Error('x'.repeat(1000)), {code: 'tight'}));
        } finally { bridge.maxMessageBytes = limit; bridge.socket.send = send; }
        expect(sent).toEqual([100]);
    });

    it('still answers a C++ call whose rejection has a throwing code or message accessor', () => {
        const sent = [];
        const send = webFront.socket.send.bind(webFront.socket);
        webFront.socket.send = buffer => { sent.push(new Uint8Array(buffer.slice(0))); };
        const text = bytes => new TextDecoder().decode(bytes.subarray(14));
        try {
            const hostileCode = Object.defineProperty(new Error('visible'), 'code', {get() { throw new Error('getter'); }});
            const hostileMessage = Object.defineProperty(new Error('x'), 'message', {get() { throw new Error('getter'); }});
            const hostileString = {toString() { throw new Error('toString'); }};
            for (const error of [hostileCode, hostileMessage, hostileString])
                expect(() => webFront.sendFunctionError(0, error)).not.toThrow();
        } finally { webFront.socket.send = send; }
        expect(sent.length).toBe(3);
        for (const frame of sent) expect(text(frame)).toContain('webfront.error');
        expect(text(sent[0])).toContain('visible');
    });

    it('rejects with the code of the failure: application, generic and reserved', async () => {
        const denied = await webFront.cppFunction('throwCodedFromCpp')().then(() => null, error => error);
        expect(denied instanceof Error).toBeTrue();
        expect(denied.code).toBe('denied');
        expect(denied.message).toBe('the user said no');
        const plain = await webFront.cppFunction('throwFromCpp')().then(() => null, error => error);
        expect(plain.code).toBe('webfront.error');
        const missing = await webFront.cppFunction('missingCppFunction')().then(() => null, error => error);
        expect(missing.code).toBe('webfront.notFound');
        const malformed = await webFront.cppFunction('integerInCpp')(NaN).then(() => null, error => error);
        expect(malformed.code).toBe('webfront.malformed');
        expect(() => { 'use strict'; missing.code = 'webfront.cancelled'; }).toThrow();
        const mistyped = await webFront.cppFunction('integerInCpp')('text').then(() => null, error => error);
        expect(mistyped.code).toBe('webfront.malformed');
    });

    it('reports to C++ the code of a rejection, and refuses a reserved code from the application', async () => {
        await expectAsync(errorChecks).toBeResolvedTo(true);
    });

    it('rejects a call on a bridge that is not connected with the disconnected code', async () => {
        const url = await webFront.cppFunction('rejectedWebSocketUrl')();
        const failingBridge = new WebFrontBridge(url);
        await failingBridge.ready.catch(() => {});
        const error = await failingBridge.cppFunction('returnFromCpp')('x').then(() => null, failure => failure);
        expect(error.code).toBe('webfront.disconnected');
    });

    it('resolves a Promise when a C++ coroutine finishes later, and rejects it with its code', async () => {
        const started = performance.now();
        await expectAsync(webFront.cppFunction('deferredEcho')('x', 150)).toBeResolvedTo('deferred:x');
        expect(performance.now() - started).toBeGreaterThanOrEqual(100);
        const error = await webFront.cppFunction('deferredFailure')().then(() => null, failure => failure);
        expect(error.code).toBe('late:failure');
        expect(error.message).toBe('rejected after a delay');
    });

    it('answers concurrent deferred calls in the order they finish', async () => {
        const echo = webFront.cppFunction('deferredEcho');
        const order = [];
        const calls = [300, 50, 150].map(delay => echo(String(delay), delay).then(value => order.push(value)));
        await Promise.all(calls);
        expect(order).toEqual(['deferred:50', 'deferred:150', 'deferred:300']);
    });

    it('abandons a call when its signal aborts or its delay passes, and stops the C++ coroutine', async () => {
        const ended = () => webFront.cppFunction('abandonedCalls')();
        const before = await ended();
        // The coroutine unwinds on the server context after the cancellation is read, not within it.
        const endedReaches = async count => {
            for (let waits = 0; waits < 300 && await ended() < count; ++waits)
                await new Promise(resolve => setTimeout(resolve, 10));
            expect(await ended()).toBe(count);
        };
        const controller = new AbortController();
        const aborted = webFront.cppFunction('abandonable', {signal: controller.signal})().then(() => null, error => error);
        await webFront.cppFunction('integerInCpp')(1);  // the call arrived: messages are processed in order
        expect(await ended()).toBe(before);
        controller.abort();
        expect((await aborted).name).toBe('AbortError');
        await endedReaches(before + 1);

        const error = await webFront.cppFunction('abandonable', {timeout: 50})().then(() => null, failure => failure);
        expect(error.code).toBe('webfront.timeout');
        await endedReaches(before + 2);

        await expectAsync(webFront.cppFunction('abandonable', {signal: controller.signal})())
            .toBeRejectedWith(controller.signal.reason);
        expect(await ended()).toBe(before + 2);  // an already aborted signal sends nothing
    });

    it('fails a typed C++ call that the page does not answer within its delay, without disconnecting', async () => {
        let release;
        window.neverAnswers = () => new Promise(resolve => { release = resolve; });
        try {
            await expectAsync(webFront.cppFunction('unansweredByBrowser')()).toBeResolvedTo('webfront.timeout');
            release(1);  // the late answer is dropped
            await expectAsync(webFront.cppFunction('integerInCpp')(2)).toBeResolvedTo(2);
        } finally {
            delete window.neverAnswers;
        }
    });

    it('drops the answer of a synchronous callback that was abandoned, and keeps calling', async () => {
        const controller = new AbortController();
        const echo = webFront.cppFunction('integerInCpp', {signal: controller.signal})(1);
        controller.abort();
        await expectAsync(echo).toBeRejected();
        await expectAsync(webFront.cppFunction('deferredEcho')('after', 10)).toBeResolvedTo('deferred:after');
        expect(webFront.pendingCalls.size).toBe(0);
    });

    it('abandons a call whose signal aborts while its arguments are encoded', async () => {
        const controller = new AbortController();
        const argument = [1];
        Object.defineProperty(argument, 0, {get: () => { controller.abort(); return 1; }, enumerable: true});
        const answer = webFront.cppFunction('integerInCpp', {signal: controller.signal})(argument);
        await expectAsync(answer).toBeRejectedWith(controller.signal.reason);
        expect(webFront.pendingCalls.size).toBe(0);
    });

    it('keeps calling after more than 65536 abandoned calls, whose identifiers it does not give again', async () => {
        const bridge = new WebFrontBridge();
        await bridge.ready;
        try {
            const send = bridge.socket.send;
            bridge.socket.send = () => {};  // C++ never receives them, so none is ever answered
            const echo = bridge.cppFunction('integerInCpp', {timeout: 1});
            const calls = Array.from({length: 70000}, () => echo(1).then(() => false, () => true));
            expect((await Promise.all(calls)).every(Boolean)).toBeTrue();
            bridge.socket.send = send;
            expect(bridge.abandonedCallIds.size).toBe(70000);
            bridge.nextCallId = 1;  // as after the counter wrapped
            await expectAsync(bridge.cppFunction('integerInCpp')(3)).toBeResolvedTo(3);
            expect(bridge.nextCallId).toBeGreaterThan(70001);
        } finally {
            bridge.socket.close();
        }
    });

    it('rejects an abandoned call even when its connection is already closing', async () => {
        const bridge = new WebFrontBridge();
        await bridge.ready;
        const controller = new AbortController();
        const answer = bridge.cppFunction('deferredEcho', {signal: controller.signal})('closing', 30000).then(() => null, error => error);
        bridge.socket.close();
        controller.abort();  // before the close event is handled
        expect((await answer).name).toBe('AbortError');
        expect(bridge.pendingCalls.size).toBe(0);
    });

    it('reads a C++ stream in order to its end, through a hundred thousand values', async () => {
        let expected = 0;
        for await (const value of webFront.cppStream('countingStream')(100000, '')) {
            if (value !== expected) break;
            ++expected;
        }
        expect(expected).toBe(100000);
        expect(webFront.pendingCalls.size).toBe(0);
    }, 60000);

    it('throws the failure of a stream after its values, with its code', async () => {
        const values = [];
        const error = await (async () => {
            for await (const value of webFront.cppStream('countingStream')(3, 'no more')) values.push(value);
        })().then(() => null, failure => failure);
        expect(values).toEqual([0, 1, 2]);
        expect(error?.code).toBe('stream:failed');
    });

    it('stops the C++ producer when the loop is left or the signal aborts', async () => {
        const ended = () => webFront.cppFunction('abandonedCalls')();
        const before = await ended();
        const reaches = async count => {
            for (let waits = 0; waits < 300 && await ended() < count; ++waits)
                await new Promise(resolve => setTimeout(resolve, 10));
            expect(await ended()).toBe(count);
        };
        const values = [];
        for await (const value of webFront.cppStream('endlessStream')()) {
            values.push(value);
            if (values.length === 3) break;
        }
        expect(values).toEqual([0, 1, 2]);
        await reaches(before + 1);

        const controller = new AbortController();
        const error = await (async () => {
            for await (const value of webFront.cppStream('endlessStream', {signal: controller.signal})())
                if (value === 2) controller.abort();
        })().then(() => null, failure => failure);
        expect(error?.name).toBe('AbortError');
        await reaches(before + 2);

        // A falsy reason is a reason all the same: the loop throws it rather than ending.
        const falsy = new AbortController();
        const reader = webFront.cppStream('endlessStream', {signal: falsy.signal})();
        await reader.next();
        falsy.abort(0);
        await expectAsync(reader.next()).toBeRejectedWith(0);
        await reaches(before + 3);
        expect(webFront.pendingCalls.size).toBe(0);
    });

    it('keeps the latest value of a published stream, and refuses to read a stream as a single answer', async () => {
        const values = [];
        for await (const value of webFront.cppStream('publishingStream', {latest: true})(500)) values.push(value);
        expect(values.at(-1)).toBe(499);
        await expectAsync(webFront.cppFunction('countingStream')(5, '')).toBeRejectedWithError(/cppStream/);
        await expectAsync(webFront.cppStream('integerInCpp')(1).next()).toBeRejectedWithError(/stream/);
        await expectAsync(webFront.cppFunction('integerInCpp')(4)).toBeResolvedTo(4);

        // An empty stream is a stream, and a callback that returns nothing is not one.
        await expectAsync(webFront.cppStream('countingStream')(0, '').next()).toBeResolvedTo({value: undefined, done: true});
        await expectAsync(webFront.cppFunction('countingStream')(0, '')).toBeRejectedWithError(/cppStream/);
        await expectAsync(webFront.cppStream('releaseHeldEcho')().next()).toBeRejectedWithError(/stream/);
    });

    it('applies abort and return to what a finished stream still holds', async () => {
        const finished = async () => {
            for (let waits = 0; waits < 500 && webFront.pendingCalls.size; ++waits)
                await new Promise(resolve => setTimeout(resolve, 10));
        };
        const controller = new AbortController();
        const aborted = webFront.cppStream('countingStream', {signal: controller.signal})(3, '');
        await aborted.next();
        await finished();
        controller.abort('enough');
        await expectAsync(aborted.next()).toBeRejectedWith('enough');
        await expectAsync(aborted.next()).toBeResolvedTo({value: undefined, done: true});

        const returned = webFront.cppStream('countingStream')(1, 'never read');
        await returned.next();
        await finished();
        await returned.return();
        await expectAsync(returned.next()).toBeResolvedTo({value: undefined, done: true});
    });

    it('rejects a pending deferred call when its browser connection closes', async () => {
        const bridge = new WebFrontBridge();
        await bridge.ready;
        const answer = bridge.cppFunction('deferredEcho')('pending', 30000).then(() => null, error => error);
        // The server processes messages in order: this reply confirms the deferred call was received before closing.
        await bridge.cppFunction('integerInCpp')(1);
        bridge.socket.close();
        let timeout;
        const error = await Promise.race([
            answer,
            new Promise(resolve => { timeout = setTimeout(() => resolve(null), 3000); }),
        ]);
        clearTimeout(timeout);
        expect(error instanceof Error).toBeTrue();
        expect(error?.code).toBe('webfront.disconnected');
    });

    it('rejects missing functions and C++ exceptions', async () => {
        await expectAsync(webFront.cppFunction('missingCppFunction')())
            .toBeRejectedWithError(/was not found/);
        await expectAsync(webFront.cppFunction('throwFromCpp')())
            .toBeRejectedWithError('C++ callback failed');
    });

    it('receives C++ strings on both sides of the 16-bit length boundary', async () => {
        const longStringFromCpp = webFront.cppFunction('longStringFromCpp');
        for (const size of [255, 256, 65535, 65536, 65537, 1 << 20]) {
            const text = await longStringFromCpp(size);
            expect(text.length).toBe(size);
            expect(text === 'x'.repeat(size)).toBeTrue();
        }
    });

    it('echoes strings of 65536 bytes or more, multi-byte characters included, in both directions', async () => {
        const echoString = webFront.cppFunction('echoString');
        const euros = '\u20ac'.repeat(40000);  // 120000 UTF-8 bytes
        expect(await echoString(euros) === euros).toBeTrue();
        const straddling = 'x'.repeat(65534) + '\u00e9' + 'y'.repeat(10);  // the 2-byte character crosses the 65535 boundary
        expect(await echoString(straddling) === straddling).toBeTrue();
    });

    it('refuses a message past the maximum before sending it, and keeps the bridge usable', async () => {
        const echoString = webFront.cppFunction('echoString');
        const limit = webFront.maxMessageBytes;
        await expectAsync(echoString('x'.repeat(limit)))
            .toBeRejectedWithError(RangeError, /exceeds the maximum of/);
        await expectAsync(echoString('still alive')).toBeResolvedTo('still alive');
    });

    it('round-trips empty strings and rejects numbers outside C++ integer range', async () => {
        await expectAsync(webFront.cppFunction('returnFromCpp')('')).toBeResolvedTo('cpp-result:');
        const integerInCpp = webFront.cppFunction('integerInCpp');
        for (const value of [NaN, Infinity, -Infinity, 2147483648, -2147483649]) {
            await expectAsync(integerInCpp(value)).toBeRejectedWithError(/integer result range/);
        }
        await expectAsync(integerInCpp(2147483647)).toBeResolvedTo(2147483647);
        await expectAsync(integerInCpp(-2147483648)).toBeResolvedTo(-2147483648);
    });

    it('sends strings on both sides of the 16-bit length boundary', async () => {
        const lengthInCpp = webFront.cppFunction('lengthInCpp');
        await expectAsync(lengthInCpp('x'.repeat(65535))).toBeResolvedTo(65535);
        await expectAsync(lengthInCpp('x'.repeat(65536))).toBeResolvedTo(65536);
        await expectAsync(lengthInCpp('x'.repeat(3 << 20))).toBeResolvedTo(3 << 20);
    });

    it('receives a callback message and then its return value on the same connection', async () => {
        await expectAsync(webFront.cppFunction('callBackCaller')('caller-token'))
            .toBeResolvedTo('cpp-result:caller-token');
        await expectAsync(callerCall).toBeResolvedTo('caller-token');
    });

    it('receives a call that C++ broadcast to every browser from another thread', async () => {
        await expectAsync(webFront.cppFunction('broadcastFromThread')('broadcast-token')).toBeResolved();
        await expectAsync(broadcastCall).toBeResolvedTo(['broadcast-token', 401]);
    });

    it('allows C++ to await a JavaScript result', async () => {
        await expectAsync(cppResultCall).toBeResolvedTo('js-result:from-cpp');
    });

    it('resolves webFront.ready once the bridge has linked', async () => {
        await expectAsync(webFront.ready).toBeResolved();
        expect(window.location.protocol).toBe(await webFront.cppFunction('expectedProtocol')());
    });

    it('rejects a bridge whose initial connection fails', async () => {
        // C++ owns this HTTP endpoint on an OS-assigned port and refuses every upgrade.
        const url = await webFront.cppFunction('rejectedWebSocketUrl')();
        const failingBridge = new WebFrontBridge(url);
        await expectAsync(failingBridge.ready).toBeRejectedWithError('WebFront connection failed');
    });

    it('does not report an unhandled rejection when ready is never consumed', async () => {
        const url = await webFront.cppFunction('rejectedWebSocketUrl')();
        const unhandled = [];
        const onUnhandled = event => unhandled.push(event.reason);
        globalThis.addEventListener('unhandledrejection', onUnhandled);
        try {
            const failingBridge = new WebFrontBridge(url);
            await new Promise(resolve => failingBridge.socket.addEventListener('close', resolve, {once: true}));
            // Let the browser dispatch any unhandledrejection queued by the socket failure.
            await new Promise(resolve => setTimeout(resolve, 0));
            expect(unhandled).toEqual([]);
        } finally {
            globalThis.removeEventListener('unhandledrejection', onUnhandled);
        }
    });
});

// A dynamic route of the HTTP server (#454): the reply is produced by C++ at run time and streamed in chunks.
describe('Dynamic HTTP routes', () => {
    const url = '/webfront/services/test-stream/pattern.bin';
    const size = 100000; // several chunks of the server's emission buffer
    const byteAt = index => (index * 7 + 3) % 251;

    it('streams a reply produced by C++', async () => {
        const response = await fetch(`${url}?size=${size}`);
        expect(response.status).toBe(200);
        expect(response.headers.get('content-type')).toBe('application/octet-stream');
        expect(response.headers.get('cache-control')).toBe('no-store');
        expect(response.headers.get('content-length')).toBe(String(size));
        const bytes = new Uint8Array(await response.arrayBuffer());
        expect(bytes.length).toBe(size);
        let wrong = -1;
        for (let index = 0; index < size && wrong < 0; ++index) if (bytes[index] !== byteAt(index)) wrong = index;
        expect(wrong).toBe(-1);
    });

    it('answers HEAD with the headers only', async () => {
        const response = await fetch(`${url}?size=${size}`, {method: 'HEAD'});
        expect(response.status).toBe(200);
        expect(response.headers.get('content-length')).toBe(String(size));
        expect((await response.arrayBuffer()).byteLength).toBe(0);
    });

    it('refuses the other methods and answers 500 when the handler fails', async () => {
        expect((await fetch(url, {method: 'POST'})).status).toBe(405);
        expect((await fetch(`${url}?fail=1`)).status).toBe(500);
    });

    it('leaves the embedded WebFront.js to the core', async () => {
        const response = await fetch('/WebFront.js');
        expect(response.ok).toBeTrue();
        expect(response.headers.get('content-type')).toContain('javascript');
    });
});

// Byte ranges of a native file served by a route (#455): fetch with Range, and a <video> that seeks.
describe('HTTP byte ranges', () => {
    const url = '/webfront/services/test-media/seek.webm';
    const total = 5741; // fixtures/media/seek.webm, a 20-second video with no audio track.

    const bytesOf = async response => new Uint8Array(await response.arrayBuffer());

    it('announces ranges and serves a part, a suffix and an open range', async () => {
        const whole = await fetch(url);
        expect(whole.status).toBe(200);
        expect(whole.headers.get('accept-ranges')).toBe('bytes');
        const all = await bytesOf(whole);
        expect(all.length).toBe(total);

        const part = await fetch(url, {headers: {Range: 'bytes=100-199'}});
        expect(part.status).toBe(206);
        expect(part.headers.get('content-range')).toBe(`bytes 100-199/${total}`);
        expect(await bytesOf(part)).toEqual(all.slice(100, 200));

        const suffix = await fetch(url, {headers: {Range: 'bytes=-50'}});
        expect(suffix.status).toBe(206);
        expect(await bytesOf(suffix)).toEqual(all.slice(total - 50));

        const open = await fetch(url, {headers: {Range: `bytes=${total - 10}-`}});
        expect(open.status).toBe(206);
        expect(await bytesOf(open)).toEqual(all.slice(total - 10));
    });

    it('answers 416 past the end, in full for several ranges, and honours If-Range', async () => {
        const past = await fetch(url, {headers: {Range: `bytes=${total}-`}});
        expect(past.status).toBe(416);
        expect(past.headers.get('content-range')).toBe(`bytes */${total}`);

        const several = await fetch(url, {headers: {Range: 'bytes=0-1,5-6'}});
        expect(several.status).toBe(200);
        expect((await bytesOf(several)).length).toBe(total);

        const tag = (await fetch(url, {method: 'HEAD'})).headers.get('etag');
        expect(tag).toBeTruthy();
        const matching = await fetch(url, {headers: {Range: 'bytes=0-9', 'If-Range': tag}});
        expect(matching.status).toBe(206);
        const stale = await fetch(url, {headers: {Range: 'bytes=0-9', 'If-Range': '"stale"'}});
        expect(stale.status).toBe(200);
        expect((await bytesOf(stale)).length).toBe(total);
    });

    it('lets a <video> seek into the middle of the resource and resume', async () => {
        // Only the requests the video makes count: the explicit fetches above also asked for ranges.
        const video = document.createElement('video');
        video.preload = 'auto';
        video.muted = true;
        video.playsInline = true;
        document.body.append(video);
        const waits = webFrontTestAsync.steps(webFrontTestAsync.timeoutMs, () =>
            `readyState=${video.readyState}, networkState=${video.networkState}, currentTime=${video.currentTime}, ` +
            `duration=${video.duration}, paused=${video.paused}, seeking=${video.seeking}`);
        let before;
        try {
            before = (await waits.step('mediaRanges baseline', () => webFront.cppFunction('mediaRanges')())).split('\n').length;
            await waits.event(video, 'loadedmetadata', () => { video.src = url; });
            // WKWebView on a loaded macOS runner has reported a duration of 0 at loadedmetadata (#628): the duration is known
            // once durationchange has reported it, not before.
            if (!(video.duration > 19)) await waits.event(video, 'durationchange', () => {}, 'durationchange (known duration)',
                () => video.duration > 19);
            expect(video.duration).toBeGreaterThan(19);
            // WebKit can still be finishing its initial positioning at loadedmetadata. Wait for actual data and
            // accept only a seeked at the requested position, not a queued event belonging to that initial load.
            if (video.readyState < 2) await waits.event(video, 'loadeddata', () => {});
            expect(video.videoWidth).toBe(32);
            expect(video.videoHeight).toBe(32);
            const middle = video.duration / 2;
            await waits.event(video, 'seeked', () => { video.currentTime = middle; }, 'seeked (middle)',
                () => !video.seeking && Math.abs(video.currentTime - middle) < 1);
            expect(video.currentTime).toBeGreaterThan(9);
            // A queued timeupdate from seeking does not demonstrate resumed playback.
            await waits.event(video, 'timeupdate', () => video.play(), 'playback after seek',
                () => video.currentTime > middle + 0.05);
            video.pause();
            await waits.event(video, 'seeked', () => { video.currentTime = 2; }, 'seeked (back to 2s)',
                () => !video.seeking && Math.abs(video.currentTime - 2) < 1);
            expect(video.currentTime).toBeLessThan(5);
        } catch (error) {
            // The bridge can itself stall. A second, short bound keeps this diagnostic ahead of Jasmine's deadline.
            let ranges;
            try {
                ranges = await webFrontTestAsync.steps(1000).step('mediaRanges diagnostic', () => webFront.cppFunction('mediaRanges')());
            } catch (diagnostic) { ranges = diagnostic.message; }
            throw new Error(`${error.message}; mediaRanges=${JSON.stringify(ranges)}`);
        } finally {
            video.removeAttribute('src');
            video.load();
            video.remove();
        }
        // Only the requests of the video count (the explicit fetches above are before the baseline). What a media
        // engine asks is its own business: WebKit probes with a range then buffers the whole resource, GStreamer
        // (WebKitGTK) may download it without any Range. The ranges themselves are checked by the specs above; here
        // the video must have loaded this resource from the route and positioned itself in it.
        const requests = (await waits.step('mediaRanges after playback', () => webFront.cppFunction('mediaRanges')()))
            .split('\n').slice(before - 1).filter(range => range !== '');
        expect(requests.length).toBeGreaterThan(0);
    }, webFrontTestAsync.specTimeoutMs);
});

// HTTP reads bound to the browser client of the connection (#469): token and cookie, neutralized active content.
describe('Bound HTTP reads', () => {
    const readUrl = name => webFront.cppFunction('readUrl')(name);
    const settle = ms => new Promise(resolve => setTimeout(resolve, ms));

    it('binds this browser: the cookie exchange completes', async () => {
        await webFront.bound;
    });

    it('reads a granted URL with the cookie and neutralizing headers', async () => {
        await webFront.bound;
        const response = await fetch(await readUrl('hello.txt'));
        expect(response.status).toBe(200);
        expect(await response.text()).toBe('hello');
        expect(response.headers.get('cache-control')).toBe('no-store');
        expect(response.headers.get('referrer-policy')).toBe('no-referrer');
        expect(response.headers.get('x-content-type-options')).toBe('nosniff');
        expect(response.headers.get('content-security-policy')).toBe("sandbox; default-src 'none'");
        expect(response.headers.get('cross-origin-resource-policy')).toBe('same-origin');
    });

    it('refuses the same URL without the cookie, as another client would', async () => {
        await webFront.bound;
        const url = await readUrl('hello.txt');
        expect((await fetch(url, {credentials: 'omit'})).status).toBe(403);
        expect((await fetch(url)).status).toBe(200);
        const altered = url.replace(/[0-9a-f](\/[^/]*)$/, match => (match[0] === 'a' ? 'b' : 'a') + match.slice(1));
        expect((await fetch(altered)).status).toBe(403);
    });

    it('announces HTML as an octet-stream download and keeps an SVG type', async () => {
        await webFront.bound;
        const html = await fetch(await readUrl('evil.html'));
        expect(html.headers.get('content-type')).toBe('application/octet-stream');
        expect(html.headers.get('content-disposition')).toContain('attachment');
        const svg = await fetch(await readUrl('evil.svg'));
        expect(svg.headers.get('content-type')).toBe('image/svg+xml');
        expect(svg.headers.get('content-disposition')).toContain('attachment');
    });

    it('displays a granted SVG by <img> without running its script', async () => {
        await webFront.bound;
        const image = new Image();
        const loaded = new Promise((resolve, reject) => { image.onload = resolve; image.onerror = () => reject(new Error('the SVG did not load')); });
        image.src = await readUrl('evil.svg');
        await loaded;
        await settle(300);
        expect(window.__readExecuted).toBeUndefined();
    });

    it('does not execute hostile HTML opened in a frame', async () => {
        await webFront.bound;
        const frame = document.createElement('iframe');
        frame.src = await readUrl('evil.html');
        document.body.appendChild(frame);
        try {
            await settle(700);
            expect(window.__readExecuted).toBeUndefined();
        } finally {
            frame.remove();
        }
    });

    it('does not execute a hostile SVG opened in a frame', async () => {
        await webFront.bound;
        const frame = document.createElement('iframe');
        frame.src = await readUrl('evil.svg');
        document.body.appendChild(frame);
        try {
            await settle(700);
            expect(window.__readExecuted).toBeUndefined();
        } finally {
            frame.remove();
        }
    });

    it('does not run a read announced with a legacy JavaScript type as a script', async () => {
        await webFront.bound;
        for (const name of ['legacy.js', 'legacy-ecma.js']) {
            const script = document.createElement('script');
            script.src = await readUrl(name);
            document.head.appendChild(script);
            await settle(700);
            script.remove();
            expect(window.__readExecuted).toBeUndefined();
        }
    });

    it('sends the binding exchange to the application origin whatever <base href> says', async () => {
        const base = document.createElement('base');
        base.href = 'https://cdn.example.invalid/assets/';
        document.head.prepend(base);
        const realFetch = window.fetch;
        const seen = [];
        window.fetch = (input, init) => { seen.push({url: String(input), init}); return Promise.reject(new Error('stubbed')); };
        try {
            const bridge = new WebFrontBridge('ws://127.0.0.1:1');
            bridge.boundPromise.catch(() => {});
            await bridge.bindClient('0'.repeat(64));
        } finally {
            window.fetch = realFetch;
            base.remove();
        }
        expect(seen.length).toBe(1);
        const target = new URL(seen[0].url, base.href);  // resolved against the hostile base, as the browser would
        expect(target.origin).toBe(window.location.origin);
        expect(target.pathname.startsWith('/webfront/services/bind/')).toBeTrue();
        expect(seen[0].init.mode).toBe('same-origin');
        expect(seen[0].init.redirect).toBe('error');
    });

    it('derives the WebSocket address from the protocol and the directory of the page', () => {
        expect(WebFrontBridge.defaultUrl({protocol: 'http:', host: 'localhost:9002'})).toBe('ws://localhost:9002');
        expect(WebFrontBridge.defaultUrl({protocol: 'https:', host: 'app.example:443'})).toBe('wss://app.example:443');
        expect(WebFrontBridge.defaultUrl({protocol: 'http:', host: 'localhost:9002', pathname: '/index.html'})).toBe('ws://localhost:9002/');
        expect(WebFrontBridge.defaultUrl({protocol: 'http:', host: 'localhost:9002', pathname: '/s/abc/'})).toBe('ws://localhost:9002/s/abc/');
        expect(WebFrontBridge.defaultUrl({protocol: 'https:', host: 'app.example', pathname: '/s/abc/sub/page.html'})).toBe('wss://app.example/s/abc/sub/');
        const directory = window.location.pathname.slice(0, window.location.pathname.lastIndexOf('/') + 1);
        expect(WebFrontBridge.defaultUrl()).toBe(`${window.location.protocol === 'https:' ? 'wss' : 'ws'}://${window.location.host}${directory}`);
    });

    it('rejects bound when the initial connection fails', async () => {
        const bridge = new WebFrontBridge('ws://127.0.0.1:1');
        await expectAsync(bridge.bound).toBeRejected();
    });
});

// C++ also checks what it observed: it is told over this connection, after every call the specs sent.
afterAll(async () => { await webFront.cppFunction('specsFinished')(); });

await notifyBrowserReady();

describe('Reconnection of the bridge', () => {
    const until = async (predicate, what) => {
        for (let waits = 0; !predicate(); ++waits) {
            if (waits === 1000) throw new Error(`timed out waiting for ${what}`);
            await new Promise(resolve => setTimeout(resolve, 10));
        }
    };
    const Bridge = () => webFront.constructor;

    it('links again to a server stopped and restarted on its port, and says what happened', async () => {
        if (location.protocol === 'https:') return pending('the second server of this spec is not a TLS one');
        const port = await webFront.cppFunction('restartableStart')('0', location.origin);
        const bridge = new (Bridge())(`ws://127.0.0.1:${port}/`);
        const seen = [];
        try {
            bridge.reconnect = {delay: 20, maxDelay: 100};
            bridge.onConnectionChange(connection => seen.push(connection));
            let lost = 0, regained = 0;
            let former, during;
            bridge.onDisconnect(() => { ++lost; during = bridge.bound; });
            bridge.onReconnect(() => ++regained);
            await bridge.ready;
            former = bridge.bound;
            expect(await bridge.cppFunction('pageId')()).toBe(bridge.pageId);
            const pendingCall = bridge.cppFunction('pageId')();
            await pendingCall;

            await webFront.cppFunction('restartableStop')();
            await until(() => bridge.connection === 'reconnecting', 'the loss of the connection');
            const refused = await bridge.cppFunction('pageId')().then(() => null, error => error);
            expect(refused?.code).toBe('webfront.disconnected');

            await webFront.cppFunction('restartableStart')(port, location.origin);
            await until(() => bridge.connection === 'connected', 'the reconnection');
            expect(await bridge.cppFunction('pageId')()).toBe(bridge.pageId);
            expect([lost, regained]).toEqual([1, 1]);
            // A handler of the loss already saw the binding to come, not the one of the lost connection.
            expect(during).not.toBe(former);
            expect(seen).toEqual(['connected', 'reconnecting', 'connected']);
        } finally {
            bridge.reconnect = null;
            bridge.socket.close();
            await webFront.cppFunction('restartableStop')();
        }
    }, 30000);

    it('gives up after its last attempt, and stops trying when told to', async () => {
        if (location.protocol === 'https:') return pending('the second server of this spec is not a TLS one');
        const port = await webFront.cppFunction('restartableStart')('0', location.origin);
        const bridges = [new (Bridge())(`ws://127.0.0.1:${port}/`), new (Bridge())(`ws://127.0.0.1:${port}/`)];
        const [limited, stopped] = bridges;
        try {
            limited.reconnect = {attempts: 2, delay: 10, maxDelay: 20};
            stopped.reconnect = {delay: 5000, maxDelay: 5000};
            await Promise.all(bridges.map(bridge => bridge.ready));
            await webFront.cppFunction('restartableStop')();
            await until(() => limited.connection === 'closed', 'the last attempt');
            expect(limited.attemptsMade).toBe(2);
            await until(() => stopped.connection === 'reconnecting', 'the loss of the connection');
            // Stopped while an attempt is under way: its `bound` settles too.
            clearTimeout(stopped.reconnectTimer);
            stopped.open();
            const bound = stopped.bound;
            stopped.reconnect = false;
            expect(stopped.connection).toBe('closed');
            await expectAsync(bound).toBeRejected();
            expect(() => { stopped.reconnect = {delay: -1}; }).toThrowError(RangeError);
        } finally {
            for (const bridge of bridges) bridge.reconnect = null;
            await webFront.cppFunction('restartableStop')();
        }
    }, 30000);
});
