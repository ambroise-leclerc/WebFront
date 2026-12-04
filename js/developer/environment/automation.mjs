// Optional developer-window automation. Native code chooses the page and grants operations.
// This module neither grants permissions nor exports arbitrary callbacks, eval or a shell.
import {fitResult} from './testing.mjs';
const parseMessage=JSON.parse.bind(JSON), serializeMessage=JSON.stringify.bind(JSON);

/** Cuts text to at most `max` UTF-16 units, keeping its start or (fromEnd) its end, without splitting a surrogate pair:
 *  a lone surrogate cannot cross the bridge, and native code would refuse the whole message. */
export function clipText(value, max, fromEnd = false) {
    let text = String(value ?? '');
    if (text.length > max) {
        if (fromEnd) {
            let start = text.length - max;
            if ((text.charCodeAt(start) & 0xFC00) === 0xDC00) ++start;
            text = text.slice(start);
        } else {
            let end = max;
            if (end > 0 && (text.charCodeAt(end - 1) & 0xFC00) === 0xD800) --end;
            text = text.slice(0, end);
        }
    }
    return text.toWellFormed?.() ?? text;
}
export function createPreviewInspector(frame) {
    let revision = 0, observed = null, navigating = false, errorsTruncated = false;
    let pending=null, navigationTimer;
    const errors = [];
    let detachErrors = () => {};
    const loaded = () => {
        const doc=frame?.contentDocument;
        const changed=navigating || doc!==observed;
        clearTimeout(navigationTimer); pending=null;
        navigating=false;
        if (!changed) return;
        observed=doc; ++revision; errors.length=0; errorsTruncated=false; detachErrors();
        try {
            const view=frame.contentWindow;
            if (view.location.origin !== location.origin) return;
            const error = event => {
                const text=String(event.message ?? event.reason ?? 'Preview error');
                errorsTruncated ||= errors.length>=20 || text.length>512;
                if (errors.length<20) errors.push(clipText(text,512));
            };
            view.addEventListener('error',error);
            view.addEventListener('unhandledrejection',error);
            detachErrors=() => {view.removeEventListener('error',error);view.removeEventListener('unhandledrejection',error);};
        } catch { /* Cross-origin frames are refused by page(), without reading their content. */ }
    };
    const recover = attempt => {
        if (!attempt || pending!==attempt) return;
        try {
            // Cancel the provisional navigation before making the old document usable again.
            frame.contentWindow.stop();
            loaded();
        } catch { /* An inaccessible browsing context remains refused until a real load. */ }
    };
    const navigation = event => {
        clearTimeout(navigationTimer);
        const attempt=pending={id:event.detail?.id,document:frame?.contentDocument};
        navigating=true; ++revision;
        navigationTimer=setTimeout(() => recover(attempt),30000);
    };
    const failed = event => {
        if (pending && (event.detail?.id===undefined || event.detail.id===pending.id)) recover(pending);
    };
    frame?.addEventListener('load', loaded);
    frame?.addEventListener('webfront-preview-navigating', navigation);
    frame?.addEventListener('webfront-preview-failed',failed);
    frame?.addEventListener('error',failed);
    const page = () => {
        if (navigating && frame?.contentDocument?.readyState==='complete' && frame.contentDocument!==pending?.document) loaded();
        if (!frame || frame.hidden || !frame.contentDocument || navigating) throw new Error('No ready application preview');
        const doc = frame.contentDocument;
        const url = new URL(doc.URL);
        if (url.origin !== location.origin || !url.pathname.startsWith('/webfront/developer/preview/'))
            throw new Error('The preview is outside its authorized origin/path');
        if (doc.readyState !== 'complete') throw new Error('Application preview is loading');
        if (doc !== observed) loaded();
        return {doc, pageId: String(revision)};
    };
    return {
        inspect() {
            const {doc, pageId} = page();
            const elements = [];
            let truncated = errorsTruncated;
            const field = (value,max) => { const text=String(value); truncated ||= text.length>max; return clipText(text,max); };
            // Explicit IDs give stable semantic targets. Do not export form values or full HTML.
            for (const element of doc.querySelectorAll('[id]')) {
                if (element.closest('script,style,[hidden],[aria-hidden="true"],[contenteditable]')) continue;
                if (!element.getClientRects().length) continue;
                if (elements.length === 40) { truncated = true; break; }
                const form = /^(INPUT|TEXTAREA|SELECT)$/.test(element.tagName);
                elements.push({id: field(element.id,256), tag: element.tagName.toLowerCase(),
                    role: field(element.getAttribute('role') ?? '',64),
                    text: form ? '' : field([...element.childNodes].filter(node => node.nodeType === 3).map(node => node.textContent).join(''),128),
                    label: field(element.getAttribute('aria-label') ?? '',128)});
            }
            const title=field(doc.title,256);
            const result={pageId, ready:true, title, elements, errors:[...errors], truncated};
            const encoder=new TextEncoder();
            while (encoder.encode(serializeMessage(result)).length>30000) {
                if (result.errors.length) result.errors.pop();
                else if (result.elements.length) result.elements.pop();
                else break;
                result.truncated=true;
            }
            return result;
        },
        action(operation, {pageId, elementId, value}) {
            const current = page();
            if (pageId !== current.pageId) throw new Error('Preview changed; inspect again before acting');
            const element = current.doc.getElementById(elementId);
            if (!element || element.hidden || element.disabled || !element.getClientRects().length)
                throw new Error('Target is absent, hidden or disabled');
            if (operation === 'click') {
                if (!/^(BUTTON|INPUT)$/.test(element.tagName) || element.tagName === 'INPUT' && !['button','checkbox','radio','submit'].includes(element.type))
                    throw new Error('Only buttons, checkboxes and radio controls can be clicked');
                element.click();
            } else {
                if (!/^(INPUT|TEXTAREA)$/.test(element.tagName) || element.tagName === 'INPUT' && !['text','search','email','url','tel','number'].includes(element.type))
                    throw new Error('Only ordinary text and number controls can be filled');
                if (element.readOnly) throw new Error('Target is read-only');
                const view = current.doc.defaultView;
                const prototype = element.tagName === 'INPUT' ? view.HTMLInputElement.prototype : view.HTMLTextAreaElement.prototype;
                Object.getOwnPropertyDescriptor(prototype, 'value').set.call(element, value);
                element.dispatchEvent(new view.Event('input', {bubbles:true}));
                element.dispatchEvent(new view.Event('change', {bubbles:true}));
            }
            return {pageId:current.pageId, elementId, applied:true};
        },
        dispose() {
            clearTimeout(navigationTimer);
            frame?.removeEventListener('load', loaded); frame?.removeEventListener('webfront-preview-navigating',navigation);
            frame?.removeEventListener('webfront-preview-failed',failed); frame?.removeEventListener('error',failed); detachErrors();
        }
    };
}

const answerBytes = 40000;  // what a reported answer may take once escaped, inside the 56,000-byte completion
/** A callback answer the agent can read: a scalar, or a short list of scalars (typed arrays included), nothing else. */
function plainAnswer(value, depth = 0) {
    if (value === null || value === undefined) return null;
    if (typeof value === 'string' || typeof value === 'boolean') return value;
    if (typeof value === 'number') return Number.isFinite(value) ? value : String(value);
    if (depth === 0 && (Array.isArray(value) || ArrayBuffer.isView(value) && !(value instanceof DataView))) {
        if (value.length > 1000) throw new Error('The callback answered a list longer than 1000 items');
        return Array.from(value, item => plainAnswer(item, 1));
    }
    throw new Error('The callback answered a value that automation does not report');
}

/** Calls one application callback that its native owner allow-listed (the native session already checked the name). */
export async function callApplication(bridge, {callback, value}, signal) {
    if (typeof callback !== 'string' || !callback || callback.startsWith('webfront.')) throw new Error('Not an application callback');
    if (typeof bridge?.cppFunction !== 'function') throw new Error('The application bridge is not available');
    const pending = bridge.cppFunction(callback)(...(value === undefined ? [] : [value]));
    // A callback in progress cannot be interrupted from here: the run, the session's lock and the native deadline stay
    // until it returns, so that no other operation overlaps it. A cancellation is reported once it has.
    let answer;
    try {
        answer = plainAnswer(await pending);
    } catch (error) {
        if (signal?.aborted) throw new Error('Cancelled: the callback ran to its end and failed');
        throw error;
    }
    if (signal?.aborted) throw new Error('Cancelled once the callback returned; its effect was not undone');
    // An answer that cannot be reported is a failure with its reason, never a success without its value.
    if (new TextEncoder().encode(serializeMessage(answer)).length > answerBytes) throw new Error(`The callback answered more than ${answerBytes} bytes, which cannot be reported`);
    return answer;
}

const resultBytes = 56000;  // under the 60,000-byte native message limit and the bridge's 16-bit string length
/** Shrinks a result's output until its JSON, which escapes control characters to six bytes each, fits one bridge string. */
export function fitCompletion(result) {
    const encoder = new TextEncoder();
    const size = value => encoder.encode(serializeMessage(value)).length;
    const output = String(result.output ?? '');
    result = {...result, output: clipText(output,16000,true), ...(output.length>16000 ? {truncated:true} : {})};
    if (size(result)>resultBytes && result.report) {
        const report=fitResult({...result,output:''},resultBytes/2);
        result={...report,output:result.output,truncated:true};
    }
    while (size(result) > resultBytes && result.output.length) result = {...result, output: clipText(result.output, result.output.length >> 1,true), truncated: true};
    return size(result) > resultBytes ? {exitCode: result.exitCode === 0 ? 1 : result.exitCode, output: 'The result is too large to report', truncated: true} : result;
}

/** One active native run, cooperatively cancellable; poll stays responsive while a command runs. */
export function createAutomationRunner({run, exclusive, context, inspector, onState = () => {}, complete}) {
    let active = null, output = '';
    const clip = value => clipText(value,16000,true);
    return {
        get output() { return clipText(output,2048,true); },
        cancel(id) { if (active?.id === id) active.controller.abort(new Error('Interrupted by automation')); },
        async start(request) {
            if (active) {
                const result={exitCode:1,output:'Automation runner is busy',report:null};
                await complete(request.runId,result);
                return result;
            }
            const controller = new AbortController();
            const owned = active = {id:request.runId, controller};
            output = '';
            onState(`Running ${request.operation} (${request.runId})`);
            const finished = (async () => {
                let result;
                try {
                    const args = request.arguments ?? {};
                    if (request.operation === 'call') {
                        result = await exclusive(context, async () => ({exitCode:0, output:'', report:null,
                            data:{callback:args.callback, result:await callApplication(context.bridge, args, controller.signal)}}));
                    } else if (['inspect','click','fill'].includes(request.operation)) {
                        result = await exclusive(context, async () => ({exitCode:0, output:'', report:null,
                            data:request.operation === 'inspect' ? inspector.inspect() : inspector.action(request.operation,args)}));
                    } else {
                        if (!['check','build','test','preview','init','create','install','restore','embed','list','why','info','bindings'].includes(request.operation)) throw new Error('Unknown automation operation');
                        const argv = [request.operation];
                        // The packages as the inspectors' panel shows them: the graph under the manifest's roots, read from the lock.
                        if (request.operation === 'list') argv.push('--tree');
                        else if (request.operation === 'embed') {
                            if (args.provider) argv.push(args.provider);
                            else if (args.entry && args.output) argv.push(args.entry, '--output', args.output);
                            else throw new Error('embed needs either provider, or entry together with output');
                        } else {
                            for (const key of ['name','starter','directory','package','entry','pattern'])
                                if (args[key]) argv.push(args[key]);
                        }
                        result = await run(argv, {...context, signal:controller.signal, onExit:() => {}, outputLimit:16000,
                            write:text => { output = clip(output + text); }, reporter:undefined});
                        // A command that stopped because of the cancellation reports it, whatever code it chose.
                        if (controller.signal.aborted && result.exitCode !== 0) result = {...result, exitCode:130};
                    }
                } catch (error) { result = {exitCode:controller.signal.aborted ? 130 : 1, output:clip(error?.message ?? error), report:null}; }
                result = fitCompletion({...result,cancelled:controller.signal.aborted && result.exitCode===130});
                output = clip(result.output);
                // Native completion permits the next run immediately, even before its bridge reply returns.
                // Release local ownership first so polling can accept that run during the round trip.
                if (active === owned) active = null;
                onState(`${request.operation}: ${result.exitCode === 0 ? 'succeeded' : 'failed'} (${request.runId})`);
                await complete(request.runId, result);
                return result;
            })();
            return finished;
        },
        stop() { active?.controller.abort(new Error('Automation session closed')); }
    };
}

/** `call(name, ...args)` invokes a native automation callback; the page that connects holds its capability. */
export function connectAutomation({bridge, call, preview, run, exclusive, notice, ...context}) {
    if (typeof call !== 'function') throw new Error('Automation needs the page capability to call native code');
    const panel = document.createElement('section');
    panel.setAttribute('aria-label','Developer automation');
    const status = document.createElement('output');
    status.textContent = 'Automation connected';
    if (notice) announceAutomation(notice);
    const stop = document.createElement('button');
    stop.textContent = 'Stop automation operation';
    panel.append(status,stop);
    document.querySelector('header')?.append(panel);
    const inspector = createPreviewInspector(preview);
    const runner = createAutomationRunner({run, exclusive, context:{...context,bridge,preview,automation:true}, inspector,
        onState:text => {status.textContent=text;}, complete:(id,result) => call('complete',id,serializeMessage(result))});
    let stopped = false, timer, activeId;
    stop.addEventListener('click', () => { if (activeId) runner.cancel(activeId); });
    const close = () => { stopped=true; clearTimeout(timer); runner.stop(); inspector.dispose(); panel.remove(); };
    const poll = async () => {
        try {
            const request = parseMessage(await call('poll',runner.output));
            if (request?.close) { close(); globalThis.close(); return; }
            if (request?.cancel) runner.cancel(request.cancel);
            else if (request?.runId) {
                activeId = request.runId;
                // Completion is always observed, including disconnect/revocation reporting failures.
                void runner.start(request).catch(error => {status.textContent=String(error?.message ?? error);});
            }
        } catch (error) {
            status.textContent=`Automation disconnected: ${error?.message ?? error}`;
            await call('failed',clipText(error?.message ?? error,1024)).catch(() => {});
            close(); globalThis.close(); return;
        }
        if (!stopped) timer=setTimeout(poll,50);
    };
    void poll();
    return close;
}

const noticeEvent = 'webfront-automation';
/** The sentence that tells the human, in the terminal, that an agent may drive this window (set by the native owner). */
export function automationNotice() {
    return typeof globalThis.webfrontAutomationNotice === 'string' ? globalThis.webfrontAutomationNotice : '';
}
/** What `wf help` adds while automation is connected: nothing otherwise. */
export const automationHelp = () => automationNotice() ? `\nAutomation: ${automationNotice()}` : '';
/** Control characters are removed: the text comes from the native owner but ends up in a terminal. */
export function announceAutomation(text) {
    const clean = String(text ?? '').replace(/[\u0000-\u001f\u007f-\u009f]/g, ' ').trim().slice(0, 512);
    if (!clean) return;
    globalThis.webfrontAutomationNotice = clean;
    document.dispatchEvent(new CustomEvent(noticeEvent, {detail: clean}));
}
/** Calls `show(text)` for the notice that is already set and for the one that comes later; returns the unsubscribe. */
export function onAutomationNotice(show) {
    const listener = event => show(event.detail);
    document.addEventListener(noticeEvent, listener);
    if (automationNotice()) show(automationNotice());
    return () => document.removeEventListener(noticeEvent, listener);
}
