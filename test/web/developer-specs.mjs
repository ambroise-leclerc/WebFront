import {withTimers, untilReady} from './timers.mjs';
// Autonomous real-engine test: compiled WASM, npm graph, Life bridge, preview, cache and embedding.
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const assert = (condition, message) => { if (!condition) throw new Error(message); };
// Checks `predicate` (which may be async) every `every` ms until it holds; after `attempts` failed checks, throws `message`, or
// what the function `message` returns.
const eventually = async (predicate, message, {attempts = 200, every = 25} = {}) => {
    for (let attempt = 0; !(await predicate()); ++attempt) {
        if (attempt === attempts) throw new Error(typeof message === 'function' ? await message() : message);
        await delay(every);
    }
};
const profileNow = performance.now.bind(performance);
let lastPhase;
const progress = async message => {
    const time = profileNow();
    if (lastPhase) await webFront.cppFunction('test.progress')(
        `${time.toFixed(3)}ms end ${lastPhase.name} durationMs=${(time - lastPhase.time).toFixed(3)}`);
    lastPhase = {name: message, time};
    await webFront.cppFunction('test.progress')(`${time.toFixed(3)}ms begin ${message}`);
};
const call = (name, ...args) => webFront.cppFunction(`webfront.developer.${name}`)(...args);
async function readFile(path) {
    const chunks = [];
    for (let offset = 0;;) {
        const chunk = await call('read', path, offset);
        chunks.push(chunk);
        offset += chunk.length;
        if (chunk.length < 256 * 1024) return new Uint8Array(await new Blob(chunks).arrayBuffer());
    }
}
async function writeFile(path, text) {
    const id = await call('begin', path, false);
    await call('write', id, 'output', 0, new TextEncoder().encode(text));
    await call('commit', id);
}
// The page shows each wf command the harness runs, as if it had been typed. The bootstrap keeps its xterm.js terminal to
// itself, so the trace is a text view put in its place; the trace must never fail a test.
let traceView, traceWarned = false;
const traceFailed = error => {
    if (!traceWarned) { traceWarned = true; console.warn(`The command trace is unavailable: ${error?.message ?? error}`); }
};
const showTrace = () => {
    try {
        const terminal = document.getElementById('terminal');
        const view = document.createElement('pre');
        view.style.cssText = 'margin:0;height:100%;overflow:auto;font:13px monospace;color:#9aa3b2';
        for (const child of terminal.children) child.style.display = 'none';
        if (terminal.contains(document.activeElement)) document.activeElement.blur();  // no key may reach the hidden session
        terminal.append(view);
        traceView = view;
    } catch (error) { traceFailed(error); }
};
const echo = text => {
    try { traceView?.append(`${text}\n`); if (traceView) traceView.scrollTop = traceView.scrollHeight; }
    catch (error) { traceFailed(error); }
};
// Only the wf subcommand is shown, never an argument, an option value or a path; `execute` runs help for no argument.
const subcommand = ([command = 'help']) => /^[a-z][a-z-]*$/.test(command) ? command : '?';
// A wait is labelled expected only when the spec caused it: it interrupted the command (aborted its signal), or announced the time
// limit it fires. Many specs also expect a rejection, which the trace cannot tell from a defect.
const outcomeOf = (exitCode, {signal, expect}) =>
    exitCode === 0 ? 'done'
    : exitCode === 124 ? (expect === 'timeout' ? 'timeout (expected)' : 'timeout')
    : exitCode === 130 ? (signal?.aborted ? 'cancelled (expected)' : 'cancelled')
    : exitCode === undefined ? 'rejected' : `rejected (exit ${exitCode})`;
// Every actual command has a matching end marker, including expected failures, and its line in the trace.
const measured = async (name, line, context, expect, run) => {
    const started = profileNow();
    await webFront.cppFunction('test.progress')(`${started.toFixed(3)}ms begin ${name}`);
    echo(`$ ${line}`);
    let exitCode;
    try { const result = await run(); exitCode = result?.exitCode ?? 0; return result; }
    catch (error) { exitCode = error?.exitCode; throw error; }
    finally {
        const duration = profileNow() - started;
        echo(`  ${outcomeOf(exitCode, {signal: context?.signal, expect})} in ${(duration / 1000).toFixed(1)}s`);
        await webFront.cppFunction('test.progress')(`${profileNow().toFixed(3)}ms end ${name} durationMs=${duration.toFixed(3)}`);
    }
};
// `expect: 'timeout'` names a time limit the spec fires on purpose.
const execute = (args, context, {expect} = {}) =>
    measured(`command ${args.slice(0, 3).join(' ')}`, `wf ${subcommand(args)}`, context, expect, () => runtimeExecute(args, context));
let runtimeExecute, runtimeNonInteractive;
// runNonInteractive never rejects for a failed command: it resolves with its exitCode.
const nonInteractive = (args, context, {expect} = {}) =>
    measured(`non-interactive ${args.join(' ')}`, `wf ${subcommand(args)} (non-interactive)`, context, expect, () => runtimeNonInteractive(args, context));
// Ends a part of the test that does not run the others, and the --public smoke test (no local registry for the checks that
// follow the generated headers), with its report.
class Done extends Error {}
// Waits until the bootstrap page `page` (a document, or a function returning one while a frame loads) reports that its
// environment is ready, and throws at once when it reports a failure. Starting verifies the cached environment (SHA-512 of
// the archive, digest of every file through the bridge): 9 s for the first launch on a loaded hosted runner (#660), so a
// launch, the first or a later one, gets the same generous bound, and a failure names the last status it showed.
const bootstrapLimitMs = 60000;
const bootstrapped = async (page, what) => {
    const started = profileNow();
    for (let text = '';;) {
        text = (typeof page === 'function' ? page() : page)?.getElementById('status')?.textContent ?? '';
        if (text.startsWith('Bootstrap failed:')) throw new Error(`${what}: ${text}`);
        if (text.startsWith('Developer environment ready.')) return;
        if (profileNow() - started > bootstrapLimitMs)
            throw new Error(`${what} did not start in ${bootstrapLimitMs / 1000} s; its last status: ${JSON.stringify(text)}`);
        await delay(100);
    }
};
try {
    await webFront.ready;
    await bootstrapped(document, 'The bootstrap page');
    await progress('bootstrap ready');
    // `all` (no part given) runs every part in one project; a part starts from a fresh project and runs alone, in parallel
    // with the others.
    const part = await webFront.cppFunction('test.part')();
    const wants = name => part === 'all' || part === name;
    if (wants('app')) {
        const httpResponses = await Promise.all([
            fetch('/fixtures/session.html', {cache: 'no-store'}),
            fetch('/fixtures/session.html', {method: 'POST', cache: 'no-store'}),
        ]);
        assert(httpResponses[0].status === 200 && httpResponses[1].status === 501,
            'Concurrent HTTP responses must retain their own status lines');
        for (const response of httpResponses) {
            // A success keeps its connection (#765, nothing to announce in HTTP/1.1); an error closes it.
            assert((response.headers.get('Connection')?.toLowerCase() === 'close') === (response.status >= 400),
                'Only failed HTTP responses must announce closure while the bridge WebSocket stays connected');
            await response.arrayBuffer();
        }
    }
    const runtime = await import('/webfront/developer/environment/runtime.mjs');
    // The interruption of the terminal (#721): Escape in its line editor aborts the signal of the command that runs, as
    // a key of the terminal or its Stop button does. abort() presses Escape; an older published environment (--public),
    // which interrupts on Ctrl+C, has its signal aborted directly.
    const interruption = () => {
        const {LineEditor, interruptKey} = runtime;
        if (!interruptKey) {
            const controller = new AbortController();
            return {signal: controller.signal, abort: () => controller.abort(new Error('Interrupted'))};
        }
        let signal;
        const editor = new LineEditor({write: () => {}, run: (line, given) => {
            signal = given;
            return new Promise(resolve => given.addEventListener('abort', resolve, {once: true}));
        }});
        editor.handle('command\r');
        return {signal, abort: () => editor.handle(interruptKey)};
    };
    runtimeExecute = runtime.execute;
    runtimeNonInteractive = runtime.runNonInteractive;
    const config = JSON.parse(await webFront.cppFunction('webfront.developer.config')());
    showTrace();
    const environment = await (await fetch('/webfront/developer/environment/environment.json')).json();
    const currentDistribution = !config.environment.startsWith('https:');
    assert(!currentDistribution || runtime.interruptKey === '\x1b', 'The environment must interrupt a command on Escape');
    if (currentDistribution) assert(JSON.stringify(Object.keys(environment.starters)) === JSON.stringify(['app', 'life']), 'Only the application and Life starters must be shipped');
    config.starters = Object.fromEntries(Object.entries(environment.starters).map(([name, value]) => [name, {url: new URL(value.archive, new URL(config.environment, location.href)).href, integrity: value.integrity}]));
    const createFrame = () => {
        const frame = document.createElement('iframe');
        frame.title = 'WebFront tests';
        frame.style.cssText = 'position:fixed;inset:0;width:100%;height:100%;border:0;z-index:2147483647;background:white';
        return frame;
    };
    const context = {bridge: webFront, config, createFrame, preview: document.getElementById('preview'), signal: new AbortController().signal,
        write: text => console.log(text)};
    if (wants('app') && currentDistribution) assert(await execute(['create', 'pi'], context).then(() => false, error => /Unknown pinned starter/.test(error.message)),
        'The retired PI starter must not be offered');
    await execute(['create', 'life'], context);
    if (wants('app')) {
        const overwriteRefused = await execute(['create', 'life'], context).then(() => false, () => true);
        assert(overwriteRefused, 'A starter must not replace an existing project');
        const noManifest = await execute(['install', 'react@19.3.1'], context).then(() => false, error => /run wf init/.test(error.message));
        assert(noManifest, 'wf install must ask for a manifest first');
    }
    await execute(['init'], context);
    if (wants('app')) {
        const initRefused = await execute(['init'], context).then(() => false, () => true);
        assert(initRefused, 'wf init must not replace an existing manifest');
    }
    let lock;
    if (wants('app')) {
        // The Packages panel of the inspectors (#683), in the inspector's page with a connection of its own, as a detached tab
        // has: it reads the project of Life, which has no lock yet, and follows the lock that wf install writes.
        const packages = document.createElement('iframe');
        packages.title = 'WebFront inspector: packages';
        packages.style.cssText = 'position:fixed;left:0;top:0;width:760px;height:520px;border:0;z-index:2147483647;background:#141821';
        packages.src = '/webfront/developer/environment/inspector.html?panel=typescript.packages';
        document.body.append(packages);
        try {
            const panel = () => packages.contentDocument;
            const tree = () => [...(panel()?.querySelectorAll('ul.packages [role=treeitem]') ?? [])].map(item => {
                const row = item.querySelector(':scope > .row');
                return [item.getAttribute('aria-level'), row.querySelector('.package-name').textContent,
                    ...[...row.querySelectorAll('.badge')].map(badge => badge.textContent)].join(' ');
            });
            const shown = () => `${panel()?.querySelector('.status:not(.attach-status)')?.textContent} ${JSON.stringify(tree())}`;
            const slowly = {attempts: 600};
            await eventually(() => /No installed packages/.test(panel()?.querySelector('.status:not(.attach-status)')?.textContent ?? ''),
                () => `The Packages panel must say that a project without a lock has no package: ${shown()}`, slowly);
            assert(tree().length === 0, `A project without a lock has no tree: ${shown()}`);
            // Detached, the panel offers to go back to the floating window with an icon named by its action (#722).
            const attach = panel().querySelector('header button.attach');
            assert(attach && attach.textContent === '' && attach.querySelector('svg[aria-hidden="true"]'),
                `A detached panel must offer Attach as an icon: ${attach?.outerHTML}`);
            assert(attach.getAttribute('aria-label') === 'Show this panel in the floating window of the main page' && attach.title === attach.getAttribute('aria-label'),
                `The Attach icon must be named by its action: ${attach.getAttribute('aria-label')} / ${attach.title}`);

            await execute(['install', 'react@19.3.1', 'react-dom@19.3.1'], context);
            lock = await runtime.readLock(webFront);
            assert(lock.manifestDigest?.length === 64, 'The lock must record the digest of the manifest dependencies');

            // The lock changed: the panel reads it again by itself. react-dom brings scheduler and its peer react.
            await eventually(() => tree().length === 4, () => `The Packages panel must follow the lock that wf install wrote: ${shown()}`, slowly);
            const lines = tree();
            assert(lines[0] === '1 react@19.3.1' && lines[1] === '1 react-dom@19.3.1' && lines[2] === '2 react@19.3.1 peer' && /^2 scheduler@\S+$/.test(lines[3]),
                `The Packages panel must show the packages of Life under their roots: ${shown()}`);
            assert(panel().querySelector('.summary').textContent === '2 roots, 3 packages', `The panel must count the roots and the packages: ${shown()}`);
            // One click on a package gives what wf info and wf why say of it.
            [...panel().querySelectorAll('ul.packages .package-name')].find(name => name.textContent.startsWith('scheduler@')).click();
            const detail = () => panel().querySelector('.package-detail');
            assert(!detail().hidden && /^react-dom@19\.3\.1 \(root, 19\.3\.1\) > scheduler@/.test(detail().querySelector('ol.chains li').textContent),
                `A click on a package must give its chains from the roots: ${detail().textContent}`);
            assert(/License\s*MIT/.test(detail().querySelector('dl').textContent) && /sha512-/.test(detail().querySelector('dl').textContent),
                `A click on a package must describe it: ${detail().textContent}`);
            const search = panel().querySelector('input[type=search]');
            search.value = 'dom';
            search.dispatchEvent(new Event('input'));
            const found = [...panel().querySelectorAll('ul.matches button')].map(button => button.textContent);
            assert(found.length === 1 && found[0] === 'react-dom@19.3.1', `The search must find the packages by name: ${found}`);
        } finally { packages.remove(); }
    }
    const manifest = JSON.parse(new TextDecoder().decode(await readFile('webfront.project.json')));
    if (wants('app')) assert(manifest.dependencies.react === '19.3.1' && manifest.dependencies['react-dom'] === '19.3.1', 'The manifest must record the requested ranges');
    // Entries and providers declared in the manifest drive wf preview and wf embed.
    manifest.entries = {main: 'ui/main.tsx'};
    manifest.providers = {LifeUI: {entry: 'main', output: 'generated/LifeUI.hpp'}};
    await writeFile('webfront.project.json', JSON.stringify(manifest, null, 2));
    if (wants('app')) {
        assert(!(await execute(['list'], context)).includes('Warning'), 'Editing entries must not desynchronize the lock');
        assert(Object.keys(lock.packages).length === 3, 'React, React DOM and scheduler must be resolved');
        const listed = await execute(['list'], context);
        assert(listed.split('\n').length === 3 && listed.includes('react@19.3.1'), 'wf list must name the installed packages');
        // The graph of the lock: react-dom brings scheduler and its peer react.
        const graph = await execute(['list', '--tree'], context);
        assert(/^react-dom@19\.3\.1  \(19\.3\.1\)$/m.test(graph) && /── scheduler@\S+  \(\S+\)$/m.test(graph) && /── react@19\.3\.1  \(peer \S+\)$/m.test(graph) &&
            graph.endsWith('2 roots, 3 packages'), `wf list --tree must show the packages under their roots: ${graph}`);
        assert(/^scheduler@\S+\n  react-dom@19\.3\.1 \(root, 19\.3\.1\) > scheduler@/.test(await execute(['why', 'scheduler'], context)), 'wf why must give the chain from a root');
        const described = await execute(['info', 'react-dom'], context);
        assert(/^  license +MIT$/m.test(described) && /^  dependents +none$/m.test(described) && /^  files +\d+ in \.webfront\/developer\/packages\//m.test(described),
            `wf info must describe a locked package: ${described}`);
        const refusal = promise => promise.then(() => '', error => error.message);
        assert(/vue is not installed/.test(await refusal(execute(['why', 'vue'], context))) &&
            /Usage: wf list \[--tree\]/.test(await refusal(execute(['list', '--all'], context))), 'wf why and wf list must refuse what they do not know');
    }
    const historyLength = history.length;
    const frame = context.preview;
    const pageFetch = globalThis.fetch;
    const scriptOutput = [];
    const runContext = (signal = new AbortController().signal) => ({...context, signal, write: text => { scriptOutput.push(text); console.log(text); }});
    const printed = async text => {
        // Starting a real Worker and compiling WASM can take more than five seconds while the other panes build.
        const deadline = performance.now() + 30000;
        while (!scriptOutput.some(line => line.includes(text))) {
            if (performance.now() >= deadline) throw new Error(`The script did not print ${text} within 30 seconds`);
            await delay(25);
        }
    };
    const failure = promise => promise.then(() => null, error => error);
    const scripts = {
        'tools/gen.ts': "export default async function (context: {args: string[]; project: any; console: Console}) {\n    const text: string = context.args.join('+');\n    await context.project.write('generated/script/out.txt', text);\n    context.console.log('wrote', text);\n}\n",
        'tools/denied.mjs': "export default async context => { await context.project.write('ui/main.tsx', 'replaced'); };\n",
        'tools/node.mjs': "import {readFileSync} from 'fs';\nexport default async () => readFileSync;\n",
        'tools/fail.mjs': "export default async context => context.exit(3);\n",
        'tools/coop.mjs': "export default context => new Promise((resolve, reject) => {\n    context.signal.addEventListener('abort', () => reject(context.signal.reason));\n    context.console.log('waiting');\n});\n",
        'tools/loop.mjs': "export default async context => { context.console.log('looping'); for (;;) {} };\n",
        'tools/big.mjs': "export default async context => { context.console.log('writing'); await context.project.write('generated/script/big.bin', new Uint8Array(4 * 1024 * 1024).fill(1)); };\n",
        'tools/unawaited.mjs': "export default async context => { context.project.write('generated/script/unawaited.txt', 'done'); };\n",
        'tools/root.mjs': "export default async context => context.console.log('root', JSON.stringify(await context.project.list()));\n",
        'tools/jsx.tsx': "export default async (context: any) => { const element = <b>x</b>; context.console.log('jsx', element.type); };\n",
    };
    if (wants('app')) {
        // wf build does not navigate; wf dev keeps one WASM context, reloads only committed output and recovers.
        assert((await runtime.complete('wf d', context)).candidates.includes('dev'), 'Completion must list wf dev');
        assert((await runtime.complete('wf build m', context)).candidates.includes('main') &&
            (await runtime.complete('wf dev m', context)).candidates.includes('main'), 'Build/dev completion must list manifest entries');
        const frameBeforeBuild = frame.contentDocument;
        const frameURLBeforeBuild = frame.contentWindow.location.href;
        await progress('build and incremental preview');
        await execute(['build'], context);
        assert(frame.contentDocument === frameBeforeBuild && frame.contentWindow.location.href === frameURLBeforeBuild,
            'wf build must leave the preview alone');
        assert((await readFile('.webfront/developer/build/app.js')).length > 0, 'wf build must publish compiled JS');
        assert(new TextDecoder().decode(await readFile('.webfront/developer/build/index.html')).includes('./app.js'), 'wf build must publish HTML and JS');
        const waitDev = (predicate, message) => eventually(predicate, message, {attempts: 300, every: 30});
        await writeFile('watch/main.ts', "import {value} from './value'; document.getElementById('root').textContent = value;\n");
        await writeFile('watch/value.ts', "export const value: string = 'watch-one';\n");
        let devOutput = '';
        const devStop = interruption();
        await withTimers([750], async clock => {
            const poll = async () => {
                await waitDev(() => clock.pending() > 0, 'Dev polling deadline was not armed');
                clock.fire(750);
            };
            const devResult = execute(['dev', 'watch/main.ts'], {...context, signal: devStop.signal,
                write: text => { devOutput += text; }}).then(() => null, error => error);
            try {
                await waitDev(() => frame.contentDocument?.getElementById('root')?.textContent === 'watch-one', 'Initial dev preview did not mount');
                await writeFile('watch/value.ts', "export const value: string = 'watch-two';\n");
                await poll();
                await waitDev(() => frame.contentDocument?.getElementById('root')?.textContent === 'watch-two', 'Changed dependency was not rebuilt');
                const lastGoodDocument = frame.contentDocument;
                const lastGoodJS = new TextDecoder().decode(await readFile('.webfront/developer/preview/app.js'));
                await writeFile('watch/value.ts', 'export const value = ;\n');
                await poll();
                await waitDev(() => frame.contentDocument?.getElementById('webfront-build-diagnostics'), 'Syntax error was not overlaid');
                assert(frame.contentDocument === lastGoodDocument && frame.contentDocument.getElementById('root').textContent === 'watch-two', 'A syntax error must preserve the running preview');
                assert(new TextDecoder().decode(await readFile('.webfront/developer/preview/app.js')) === lastGoodJS, 'A syntax error must preserve published output');
                assert(/watch\/value.ts:1:/.test(devOutput) && /watch\/value.ts:1:/.test(frame.contentDocument.getElementById('webfront-build-diagnostics').textContent), 'Terminal and overlay must locate the syntax error');
                await writeFile('watch/value.ts', "export const value: string = 'watch-three';\n");
                await poll();
                await waitDev(() => frame.contentDocument?.getElementById('root')?.textContent === 'watch-three', 'Corrected source did not recover');
                assert(!frame.contentDocument.getElementById('webfront-build-diagnostics'), 'Successful build must clear the overlay');
                await writeFile('watch/main.ts', "import {value} from './created'; document.getElementById('root').textContent = value;\n");
                await poll();
                await waitDev(() => frame.contentDocument?.getElementById('webfront-build-diagnostics'), 'Missing import was not reported');
                await writeFile('watch/created.ts', "export const value = 'watch-created';\n");
                await poll();
                await waitDev(() => frame.contentDocument?.getElementById('root')?.textContent === 'watch-created', 'Creating a missing import must recover');
                assert(history.length === historyLength, 'Dev reloads must replace session history');
            } finally { devStop.abort(); }
            assert((await devResult)?.exitCode === 130, 'An interruption must stop dev with exit code 130');
            const afterStop = frame.contentDocument;
            await writeFile('watch/created.ts', "export const value = 'must-not-rebuild';\n");
            assert(clock.pending() === 0, 'Stopped dev must remove its polling timer');
            assert(frame.contentDocument === afterStop && frame.contentDocument.getElementById('root').textContent === 'watch-created', 'Stopped dev must not rebuild or reload');
            assert(JSON.parse(new TextDecoder().decode(await call('list', '.webfront/developer/staging'))).length === 0, 'Stopped dev must leave no staging');
        });
        // Each named entry gets its own relative HTML/assets when building all manifest entries.
        await writeFile('webfront.project.json', JSON.stringify({...manifest, entries: {one: 'watch/value.ts', two: 'watch/created.ts'}}));
        await execute(['build'], context);
        for (const name of ['one', 'two']) assert((await readFile(`.webfront/developer/build/${name}/index.html`)).length > 0, `Missing build entry ${name}`);
        const firstEntryBuild = new TextDecoder().decode(await readFile('.webfront/developer/build/one/app.js'));
        const secondEntryBuild = new TextDecoder().decode(await readFile('.webfront/developer/build/two/app.js'));
        await writeFile('watch/created.ts', 'export const value = ;\n');
        assert(await execute(['build'], context).then(() => false, () => true), 'A failed build must reject');
        assert(new TextDecoder().decode(await readFile('.webfront/developer/build/one/app.js')) === firstEntryBuild &&
            new TextDecoder().decode(await readFile('.webfront/developer/build/two/app.js')) === secondEntryBuild, 'Failure in a later entry must preserve the entire previous build');
        await writeFile('watch/created.ts', "export const value = 'must-not-rebuild';\n");
        await writeFile('webfront.project.json', JSON.stringify(manifest));
        await progress('Life preview and bridge');
        // Exercise the maintained public application rather than the retired PI demo.
        await execute(['preview'], context);
        await eventually(() => frame.contentDocument?.querySelector('[data-testid="pattern-blinker"]'), 'Life preview did not mount', {every: 50});
        assert(history.length === historyLength, 'Preview rebuilds must not accumulate session history');
        const life = frame.contentDocument;
        const button = name => life.querySelector(`[data-testid="${name}"]`);
        const waitFor = (predicate, message) => eventually(predicate, message, {attempts: 100, every: 30});
        const packed = new Uint8Array(128);
        for (const i of [330, 331, 332]) packed[i >> 3] |= 1 << (i & 7);
        const next = await webFront.cppFunction('life.step')(packed);
        if (!(next instanceof Uint8Array) || next.length !== 128) throw new Error('Expected 128 packed Life bytes');
        const expected = new Uint8Array(128);
        for (const i of [299, 331, 363]) expected[i >> 3] |= 1 << (i & 7);
        if (!next.every((byte, i) => byte === expected[i])) throw new Error('Incorrect packed Life bit order');
        for (const value of [new Uint8Array(127), new Int8Array(128), '0'.repeat(1024)]) {
            const rejected = await webFront.cppFunction('life.step')(value).then(() => false, () => true);
            if (!rejected) throw new Error('Malformed Life grid accepted');
        }
        button('pattern-blinker').click();
        await waitFor(() => button('population').textContent === '3', 'Blinker population');
        button('step').click();
        await waitFor(() => button('generation').textContent === '0001', 'C++ Life step');
        assert(button('population').textContent === '3', 'Blinker must preserve its population');
        button('play').click();
        await waitFor(() => Number(button('generation').textContent) >= 3, 'Life animation');
        button('play').click();
        // Clear invalidates a possible in-flight generation and stops the timer.
        button('clear').click();
        await delay(400);
        assert(button('generation').textContent === '0000' && button('population').textContent === '0', 'Clear must discard stale replies');
        // Paint across an octet boundary, then let C++ eliminate the two isolated cells.
        button('view').click();
        await waitFor(() => button('view').getAttribute('aria-pressed') === 'true', 'Plan view');
        const canvas = life.querySelector('canvas');
        const paint = x => {
            const rect = canvas.getBoundingClientRect();
            canvas.dispatchEvent(new frame.contentWindow.MouseEvent('click', {bubbles: true,
                clientX: rect.left + (209 + x * 17 + 7) * rect.width / 960,
                clientY: rect.top + (65 + 7) * rect.height / 680}));
        };
        paint(7);
        await waitFor(() => button('population').textContent === '1', 'Plant the last bit of an octet');
        paint(7);
        await waitFor(() => button('population').textContent === '0', 'Toggle a packed cell off');
        paint(7);
        await waitFor(() => button('population').textContent === '1', 'Plant the first cell');
        paint(8);
        await waitFor(() => button('population').textContent === '2', 'Plant across the octet boundary');
        button('step').click();
        await waitFor(() => button('generation').textContent === '0001' && button('population').textContent === '0', 'C++ evolves painted packed cells');
        button('view').click();
        button('pattern-glider').click();
        await waitFor(() => button('population').textContent === '5', 'Glider population');
        for (let i = 1; i <= 4; i++) {
            await waitFor(() => !button('step').disabled, 'Single step readiness');
            button('step').click();
            await waitFor(() => Number(button('generation').textContent) === i, 'Glider generation');
        }
        assert(button('population').textContent === '5', 'C++ glider survives four steps');
        assert(life.querySelector('canvas').width > 0 && !life.querySelector('[role="alert"]').textContent, 'Life canvas rendered without errors');
        await execute(['embed', 'LifeUI'], context);
        const lifeHeader = await webFront.cppFunction('test.header')('LifeUI');
        await execute(['embed', 'ui/main.tsx', '--output', 'generated/LifeUI.hpp'], context);
        assert(await webFront.cppFunction('test.header')('LifeUI') === lifeHeader, 'Life header must be deterministic');
        if (!config.registryExplicit) throw new Done('Public distribution: WASM + npm + TSX + Life animation + deterministic headers passed');
        if (part === 'app') throw new Done('Application: WASM + npm + TSX + Life animation + deterministic headers passed');
    }
    if (wants('scripts')) {
        // The application path above needs React DOM. Cache/command regressions do not: keep a small
        // real graph instead of repeatedly transferring React DOM's server/development files through the bridge.
        manifest.dependencies = {react: '19.3.1', 'webfront-fixture-lib': '1.0.0'};
        await writeFile('webfront.project.json', JSON.stringify(manifest, null, 2));
        await execute(['install', '--update'], context);
        lock = await runtime.readLock(webFront);
        assert(Object.keys(lock.packages).length === 2 && !lock.roots['react-dom'], 'Command fixtures must not retain the application dependency graph');
        // A dependency added by hand desynchronizes the lock: commands say so and nothing is resolved implicitly.
        manifest.dependencies.scheduler = '*';
        await writeFile('webfront.project.json', JSON.stringify(manifest, null, 2));
        assert((await execute(['list'], context)).startsWith('Warning'), 'A desynchronized lock must be reported');
        const refused = await execute(['install'], context).then(() => false, error => /wf install --update/.test(error.message));
        assert(refused, 'wf install must not resolve a desynchronized manifest');
        delete manifest.dependencies.scheduler;
        await writeFile('webfront.project.json', JSON.stringify(manifest, null, 2));
        assert(/Installed 2 packages/.test(await execute(['install'], context)), 'A consistent lock must install its exact graph');
        // wf restore rebuilds an emptied cache from the lock alone, from the application's local registry although the
        // manifest names another one; --offline only checks the cache, without any request.
        const requests = [];
        globalThis.fetch = (input, init) => {
            requests.push(new URL(input instanceof Request ? input.url : input, location.href).href);
            return pageFetch(input, init);
        };
        try {
            const emptied = await call('begin', '.webfront/developer/packages', true);
            await call('commit', emptied);
            const missing = await execute(['restore', '--offline'], context).then(() => '', error => error.message);
            assert(/react@19\.3\.1 \(missing\)/.test(missing) && requests.length === 0, 'An offline check must list missing packages without any request');
            await writeFile('webfront.project.json', JSON.stringify({...manifest, registry: 'https://registry.invalid/'}, null, 2));
            const restored = await execute(['restore'], context);
            assert(/Restored 2 of 2 packages/.test(restored) && restored.includes('Registry: /fixtures/registry/ (application option)'), `wf restore must use and name the application registry: ${restored}`);
            assert(requests.length > 0 && requests.every(url => url.startsWith(`${location.origin}/fixtures/registry/`)), 'wf restore must contact the application registry only');
            requests.length = 0;
            assert(/Cache verified offline: 2 packages/.test(await execute(['restore', '--offline'], context)) && requests.length === 0, 'A complete cache must verify offline');
        } finally {
            globalThis.fetch = pageFetch;
        }
        await writeFile('webfront.project.json', JSON.stringify(manifest, null, 2));
        const previous = frame.contentWindow.location.href;
        await writeFile('restore/main.js', "import value from 'webfront-fixture-lib'; document.getElementById('root').textContent = value;\n");
        await execute(['preview', 'restore/main.js'], context);
        const restoredMounted = () => frame.contentDocument?.getElementById('root')?.textContent === 'webfront-fixture-lib@1.0.0';
        await eventually(() => frame.contentWindow.location.href !== previous && restoredMounted(), 'The preview did not build from the restored cache',
            {attempts: 300, every: 50});
        const absent = await execute(['install', 'webfront-fixture-absent'], context).then(() => '', error => error.message);
        assert(/HTTP 404/.test(absent), 'A package absent from the registry must reject');
        const failed = await execute(['install', 'INVALID-NPM-NAME'], context).then(() => false, () => true);
        assert(failed, 'Missing packages must reject');
        assert(JSON.stringify(await runtime.readLock(webFront)) === JSON.stringify(lock), 'A failed install must preserve the lock');
        await progress('scripts and cancellation');
        // wf run and wf exec: WebFront scripts in a dedicated Worker, under the manifest permissions.
        for (const [path, text] of Object.entries(scripts)) await writeFile(path, text);
        const mainBefore = await readFile('ui/main.tsx');
        const scriptManifest = {...manifest, permissions: {files: ['tools'], publish: ['generated/script']},
            scripts: Object.fromEntries([...Object.keys(scripts).map(path => [path.split('/')[1].split('.')[0], path]), ['listing', 'wf list'], ['nested', 'wf run --timeout 120 loop']])};
        await writeFile('webfront.project.json', JSON.stringify(scriptManifest, null, 2));
        assert(/Script gen completed/.test(await execute(['run', 'gen', 'a', 'b'], runContext())), 'A TypeScript script must run');
        assert(new TextDecoder().decode(await readFile('generated/script/out.txt')) === 'a+b' && scriptOutput.includes('wrote a+b\r\n'), 'The script must write an allowed file and stream its console');
        assert(/react@19\.3\.1/.test(await execute(['run', 'listing'], runContext())), 'A script may run a wf command');
        const denied = await failure(execute(['run', 'denied'], runContext()));
        assert(/Permission denied: writing ui\/main\.tsx/.test(denied?.message) && denied.exitCode === 1, `A context operation outside the permissions must be refused: ${denied}`);
        assert(new TextDecoder().decode(await readFile('ui/main.tsx')) === new TextDecoder().decode(mainBefore), 'A refused write must not change the file');
        const node = await failure(execute(['run', 'node'], runContext()));
        assert(/"fs" is a Node\.js API/.test(node?.message), `A Node.js import must be refused while loading: ${node}`);
        const exited = await failure(execute(['run', 'fail'], runContext()));
        assert(exited?.exitCode === 3 && /exited with code 3/.test(exited.message), 'A non-zero exit code must be propagated');
        const cooperative = interruption();
        const waiting = failure(execute(['run', 'coop'], runContext(cooperative.signal)));
        await printed('waiting');
        cooperative.abort(new Error('Interrupted'));
        const stopped = await waiting;
        assert(stopped?.exitCode === 130 && !/grace period/.test(stopped.message), `An interruption must stop a cooperative script: ${stopped}`);
        const interrupt = interruption();
        const looping = failure(execute(['run', 'loop'], runContext(interrupt.signal)));
        await printed('looping');
        await withTimers([2000], async clock => {
            interrupt.abort(new Error('Interrupted'));
            clock.fire(2000);
            const killed = await looping;
            assert(killed?.exitCode === 130 && /terminated after the 2 s grace period/.test(killed.message), `A busy script must be terminated after an interruption: ${killed}`);
        });
        // Real Worker/bridge preparation gets a generous bound; only the deadline under test is advanced.
        for (const target of ['loop', 'nested']) {
            scriptOutput.length = 0;
            await withTimers([60000, 2000], async clock => {
                const running = failure(execute(['run', '--timeout', '60', target], runContext(), {expect: 'timeout'}));
                await printed('looping');
                clock.fire(60000);
                clock.fire(2000);
                const timedOut = await running;
                assert(timedOut?.exitCode === 124 && /stopped at its time limit/.test(timedOut.message), `The inherited time limit must stop ${target}: ${timedOut}`);
            });
        }
        assert(/react@19\.3\.1/.test(await execute(['list'], context)), 'The terminal must stay usable after a termination');
        assert(/completed/.test(await execute(['run', 'unawaited'], runContext())), 'A script that does not await its write must complete');
        assert(new TextDecoder().decode(await readFile('generated/script/unawaited.txt')) === 'done', 'A write the script did not await must be applied');
        await execute(['run', 'root'], runContext());
        assert(scriptOutput.includes('root ["generated/","tools/"]\r\n'), `The root must list the entries leading to granted paths: ${scriptOutput.filter(line => line.startsWith('root'))}`);
        await execute(['run', 'jsx'], runContext());
        assert(scriptOutput.includes('jsx b\r\n'), 'A TSX script must compile its JSX with the automatic runtime');
        // A stop during a large write: the file is either untouched or complete, and no staging is left.
        const writing = interruption();
        const big = failure(execute(['run', 'big'], runContext(writing.signal)));
        await printed('writing');
        writing.abort(new Error('Interrupted'));
        await big;
        const written = await readFile('generated/script/big.bin').then(bytes => bytes.length, () => 0);
        assert(written === 0 || written === 4 * 1024 * 1024, `A stopped write must leave no partial file: ${written} bytes`);
        const staged = JSON.parse(new TextDecoder().decode(await call('list', '.webfront/developer/staging')));
        assert(staged.length === 0, `A stopped write must leave no staged files: ${staged}`);
        // wf exec runs the webfront.bin entry of an installed package, never an npm bin.
        await execute(['install', 'webfront-fixture-tool', 'webfront-fixture-nodebin'], context);
        assert(/completed/.test(await execute(['exec', 'webfront-fixture-tool', 'hello'], runContext())), 'wf exec must run a WebFront entry');
        assert(/^webfront-fixture-lib@1\.\d+\.\d+ hello$/.test(new TextDecoder().decode(await readFile('generated/script/tool.txt'))), 'The entry must bundle its locked dependency');
        assert(/only declares an npm "bin"/.test((await failure(execute(['exec', 'webfront-fixture-nodebin'], runContext())))?.message), 'A package with only an npm bin must be refused');
        assert(/no WebFront executable entry/.test((await failure(execute(['exec', 'webfront-fixture-lib'], runContext())))?.message), 'A browser package without an entry must be refused');
        if (part === 'scripts') throw new Done('Scripts, packages and wf exec passed');
    }
    if (wants('typescript')) {
        await progress('TypeScript checks');
        // wf check: a real TypeScript type check in a Worker, with the typescript and the declarations of the lock, all
        // served by the local registry.
        const checkRequests = [];
        globalThis.fetch = async (input, init) => {
            const url = new URL(input instanceof Request ? input.url : input, location.href).href;
            checkRequests.push(url);
            try { return await pageFetch(input, init); }
            catch (error) { throw new Error(`Registry request failed: ${url}: ${error.message}`, {cause: error}); }
        };
        const checkFiles = {
            'tsconfig.json': JSON.stringify({compilerOptions: {strict: true, target: 'ES2022', module: 'ESNext', moduleResolution: 'Bundler', lib: ['ES2022']}, include: ['check']}),
            'check/main.ts': "import {answer, area} from 'webfront-fixture-typed';\nimport {legacy} from 'webfront-fixture-legacy';\nimport {greet} from 'webfront-fixture-untyped';\nimport {twice} from './util';\n" +
                "export const total: number = twice(answer) + area({width: 2, height: 3});\nexport const word: string = greet(legacy);\n",
            'check/util.ts': 'export const twice = (value: number): number => 2 * value;\n',
        };
        for (const [path, text] of Object.entries(checkFiles)) await writeFile(path, text);
        const packageReads = new Map();
        const checkBridge = {socket: webFront.socket, cppFunction: name => name !== 'webfront.developer.read' ? webFront.cppFunction(name) :
            (path, offset) => {
                if (!path.startsWith('.webfront/developer/packages/')) return webFront.cppFunction(name)(path, offset);
                const key = `${path}:${offset}`;
                if (!packageReads.has(key)) {
                    const reading = webFront.cppFunction(name)(path, offset).catch(error => {
                        packageReads.delete(key);
                        throw error;
                    });
                    packageReads.set(key, reading);
                }
                return packageReads.get(key);
            }};
        const retryFile = '.webfront/developer/packages/cache-retry-fixture/probe.txt';
        const retryRead = checkBridge.cppFunction('webfront.developer.read');
        assert(await retryRead(retryFile, 0).then(() => false, () => true), 'The first missing package read must fail');
        await writeFile(retryFile, 'recovered');
        assert(new TextDecoder().decode(await retryRead(retryFile, 0)) === 'recovered', 'A rejected package read must be retried');
        const checked = async (args = [], extra = {}) => {
            scriptOutput.length = 0;
            const result = await execute(['check', ...args], {...runContext(), bridge: checkBridge, ...extra}).then(text => ({text}), error => ({error}));
            return {...result, output: scriptOutput.join('')};
        };
        try {
            assert(/needs the typescript package: run wf install typescript@6/.test((await checked()).error?.message), 'wf check must ask for typescript');
            await progress('install TypeScript 4.9.5');
            await execute(['install', 'typescript@4.9.5'], context);
            const old = await checked();
            assert(/supports typescript 5\.x and 6\.x .* not typescript@4\.9\.5/.test(old.error?.message), `An unsupported typescript must be refused: ${old.error}`);
            await progress('install TypeScript 5.9.3 and declarations');
            await execute(['install', 'typescript@5.9.3', 'webfront-fixture-typed', 'webfront-fixture-legacy', 'webfront-fixture-untyped', '@types/webfront-fixture-untyped'], context);
            const five = await checked();
            assert(five.text && five.output.includes('No type errors in 2 project files (TypeScript 5.9.3).'), `TypeScript 5.9 must accept the project: ${five.error}\n${five.output}`);
            await progress('install TypeScript 6.0.3');
            await execute(['install', 'typescript@6.0.3'], context);
            const six = await checked();
            assert(/Type check completed/.test(six.text) && six.output.includes('No type errors in 2 project files (TypeScript 6.0.3).'), `TypeScript 6.0 must accept the project: ${six.error}\n${six.output}`);
            assert(checkRequests.length > 0 && checkRequests.every(url => url.startsWith(`${location.origin}/fixtures/registry/`)), `typescript must come from the local registry: ${checkRequests}`);
        } finally {
            globalThis.fetch = pageFetch;
        }
        await writeFile('check/util.ts', 'export const twice = (value: number): number => `${value}`;\n');
        const typeError = await checked();
        assert(typeError.error?.exitCode === 1 && typeError.output.includes("check/util.ts(1,49): error TS2322: Type 'string' is not assignable to type 'number'.") &&
            typeError.output.includes('Found 1 error in 1 file.'), `A type error must be reported with its file, line, column and code: ${typeError.error}\n${typeError.output}`);
        await writeFile('check/util.ts', checkFiles['check/util.ts']);
        const bounded = await checked([], {snapshotBounds: {files: 20, bytes: 64 * 1024 * 1024, entries: 1000}});
        assert(bounded.error?.exitCode === 1 && /the snapshot reached its bounds \(20 files, 64 MiB\): \d+ files were not loaded and are treated as missing/.test(bounded.output),
            `A snapshot past its bounds must be reported: ${bounded.error}\n${bounded.output}`);
        // NodeNext takes the module format from a package.json above the included directory, and composite keeps implying
        // declaration under noEmit.
        await writeFile('esm-check/package.json', JSON.stringify({type: 'module'}));
        await writeFile('esm-check/src/main.ts', 'export const value: number = await Promise.resolve(1);\n');
        await writeFile('tsconfig.json', JSON.stringify({compilerOptions: {strict: true, target: 'ES2022', module: 'NodeNext', moduleResolution: 'NodeNext',
            lib: ['ES2022'], composite: true, declarationMap: true, incremental: true}, include: ['esm-check/src']}));
        const esm = await checked();
        assert(esm.text && esm.output.includes('No type errors in 1 project file (TypeScript 6.0.3).'), `A valid NodeNext composite project must pass: ${esm.error}\n${esm.output}`);
        assert(await readFile('tsconfig.tsbuildinfo').then(() => false, () => true), 'An incremental check must not write build information');
        await writeFile('tsconfig.json', checkFiles['tsconfig.json']);
        // Without a tsconfig.json, the project's own .d.ts files are roots: an ambient `declare module '*.css'` types a
        // side-effect-free `import './style.css'` that nothing else references (#501).
        await writeFile('dts-check/main.ts', "import styles from './style.css';\nexport const name: string = styles;\n");
        await writeFile('dts-check/style.css', '.a{}');
        const withoutConfig = {...checkBridge, cppFunction: name => name !== 'webfront.developer.read' ? checkBridge.cppFunction(name) :
            (path, offset) => path === 'tsconfig.json' ? Promise.reject(new Error('Cannot read project file: tsconfig.json')) : checkBridge.cppFunction(name)(path, offset)};
        const manifestBeforeDeclarations = JSON.stringify(manifest);
        await writeFile('webfront.project.json', JSON.stringify({...manifest, entries: {declarations: 'dts-check/main.ts'}}));
        const undeclared = await checked([], {bridge: withoutConfig});
        assert(undeclared.error?.exitCode === 1 && /dts-check\/main\.ts\(1,\d+\): error TS2307/.test(undeclared.output),
            `A stylesheet import without a declaration must fail: ${undeclared.error}\n${undeclared.output}`);
        await writeFile('dts-check/style.d.ts', "declare module '*.css' { const text: string; export default text; }\n");
        const declared = await checked([], {bridge: withoutConfig});
        assert(declared.text && declared.output.includes('No type errors in 2 project files'),
            `A project .d.ts must be checked with the entries: ${declared.error}\n${declared.output}`);
        // A declaration at the project root applies to an entry in a subdirectory, which lists only its own subtree.
        await writeFile('dts-root/main.ts', "import styles from './style.css';\nexport const name: string = styles;\n");
        await writeFile('webfront.project.json', JSON.stringify({...manifest, entries: {declarations: 'dts-root/main.ts'}}));
        const rootUndeclared = await checked([], {bridge: withoutConfig});
        assert(rootUndeclared.error?.exitCode === 1 && /dts-root\/main\.ts\(1,\d+\): error TS2307/.test(rootUndeclared.output),
            `An entry in a subdirectory without any declaration must fail: ${rootUndeclared.error}\n${rootUndeclared.output}`);
        await writeFile('globals.d.ts', "declare module '*.css' { const text: string; export default text; }\n");
        const rootDeclared = await checked([], {bridge: withoutConfig});
        assert(rootDeclared.text && rootDeclared.output.includes('No type errors in 2 project files'),
            `A root .d.ts must be checked with an entry of a subdirectory: ${rootDeclared.error}\n${rootDeclared.output}`);
        // The module-format variants of declaration files are roots as well (the root's globals.d.ts is still there: 4 files).
        await writeFile('dts-mod/main.ts', "import text from './a.txt';\nimport table from './b.csv';\nexport const both: string = text + table;\n");
        await writeFile('webfront.project.json', JSON.stringify({...manifest, entries: {declarations: 'dts-mod/main.ts'}}));
        const modUndeclared = await checked([], {bridge: withoutConfig});
        assert(modUndeclared.error?.exitCode === 1 && /dts-mod\/main\.ts\(1,\d+\): error TS2307/.test(modUndeclared.output),
            `Imports without a declaration must fail: ${modUndeclared.error}\n${modUndeclared.output}`);
        await writeFile('types.d.mts', "declare module '*.txt' { const text: string; export default text; }\n");
        await writeFile('dts-mod/more.d.cts', "declare module '*.csv' { const table: string; export default table; }\n");
        const modDeclared = await checked([], {bridge: withoutConfig});
        assert(modDeclared.text && modDeclared.output.includes('No type errors in 4 project files'),
            `.d.mts and .d.cts declarations must be checked with the entries: ${modDeclared.error}\n${modDeclared.output}`);
        await writeFile('webfront.project.json', manifestBeforeDeclarations);
        // A long check is synchronous in its Worker: an interruption terminates it after the grace period, and nothing is written.
        const slow =['type Build<N extends number, T extends 0[] = []> = T["length"] extends N ? T : Build<N, [...T, 0]>;'];
        for (let n = 400; n < 1000; ++n) slow.push(`export const v${n}: Build<${n}>['length'] = ${n};`);
        await writeFile('check/slow.ts', slow.join('\n') + '\n');
        const listing = async path => new TextDecoder().decode(await call('list', path));
        const before = [await listing(''), await listing('check')];
        const stopCheck = interruption();
        scriptOutput.length = 0;
        const longCheck = failure(execute(['check'], {...runContext(stopCheck.signal), bridge: checkBridge}));
        await printed('Checking 3 root files');
        await withTimers([2000], async clock => {
            stopCheck.abort(new Error('Interrupted'));
            clock.fire(2000);
            const checkStopped = await longCheck;
            assert(checkStopped?.exitCode === 130 && /Type check interrupted \(terminated after the 2 s grace period\)/.test(checkStopped.message),
                `An interruption must terminate a long check after the grace period: ${checkStopped}`);
        });
        assert(JSON.stringify([await listing(''), await listing('check')]) === JSON.stringify(before), 'A check must not write any project file');
        assert(JSON.parse(await listing('.webfront/developer/staging')).length === 0, 'A check must leave no staged files');
        assert(/typescript@6\.0\.3/.test(await execute(['list'], context)), 'The terminal must stay usable after a stopped check');
        if (part === 'typescript') throw new Done('Type checks passed');
    }
    if (wants('jasmine')) {
        // wf test: the specs of the manifest under the locked jasmine-core, in a frame of this page.
        const testOutput = [];
        let testRun = 0;
        await progress('Jasmine runs');
        const tested = async (args = [], extra = {}, expectation = {}) => {
            const label = `wf test #${++testRun} ${args.join(' ')}`;
            const started = profileNow();
            await webFront.cppFunction('test.progress')(`${started.toFixed(3)}ms begin ${label}`);
            testOutput.length = 0;
            let report = null;
            const result = await execute(['test', ...args], {...runContext(), write: text => testOutput.push(text), onReport: value => { report = value; }, ...extra}, expectation)
                .then(text => ({text}), error => ({error}));
            await webFront.cppFunction('test.progress')(`${profileNow().toFixed(3)}ms end ${label} durationMs=${(profileNow() - started).toFixed(3)} status=${report?.status ?? result.error?.message ?? 'done'}`);
            return {...result, report, output: testOutput.join('')};
        };
        const readManifest = async () => JSON.parse(new TextDecoder().decode(await readFile('webfront.project.json')));
        const specsOf = async specs => writeFile('webfront.project.json', JSON.stringify({...await readManifest(), test: {specs}}, null, 2));
        assert(/No specs: declare "test"/.test((await tested()).error?.message), 'wf test must ask for declared specs');
        await writeFile('tests/pass.spec.js', "describe('passing', () => {\n    it('adds', () => expect(1 + 1).toBe(2));\n    it('is pending', () => pending('not yet'));\n" +
            "    it('awaits', async () => { await Promise.resolve(); expect(true).toBeTrue(); });\n});\n");
        await specsOf(['tests/pass.spec.js']);
        assert(/jasmine-core is not installed: run wf install jasmine-core/.test((await tested()).error?.message), 'wf test must ask for jasmine-core');
        const testRequests = [];
        globalThis.fetch = (input, init) => {
            testRequests.push(new URL(input instanceof Request ? input.url : input, location.href).href);
            return pageFetch(input, init);
        };
        try { await execute(['install', 'jasmine-core'], context); } finally { globalThis.fetch = pageFetch; }
        assert(testRequests.length > 0 && testRequests.every(url => url.startsWith(`${location.origin}/fixtures/registry/`)), `jasmine-core must come from the local registry: ${testRequests}`);
        const testLock = await runtime.readLock(webFront);
        const jasmineVersion = testLock.packages[testLock.roots['jasmine-core'].id].version;
        const passing = await tested();
        assert(passing.text && passing.report?.status === 'passed' && passing.report.exitCode === 0 && passing.report.total === 3 && passing.report.passed === 2 &&
            passing.report.pending === 1 && passing.report.failed === 0 && passing.report.jasmine === jasmineVersion,
            `Passing specs must be reported exactly: ${passing.error}\n${JSON.stringify(passing.report)}`);
        assert(passing.output.startsWith('.*.') && passing.text.startsWith('PASSED: 3 specs, 0 failures, 1 pending') && /PENDING passing is pending: not yet/.test(passing.text) &&
            passing.text.includes(`jasmine-core ${jasmineVersion}`), `The terminal must show the progress and the summary: ${passing.output}\n${passing.text}`);
        assert(!document.querySelector('iframe[title="WebFront tests"]'), 'The runner frame must be removed after a run');
        // A failing spec and the asynchronous failures: a late exception, an unhandled rejection, a spec reaching the bridge.
        await writeFile('tests/fail.spec.ts', "describe('failing', () => {\n    it('fails with a message', () => { const expected: number = 1; expect(expected).toBe(2); });\n});\n");
        await writeFile('tests/async.spec.js', "describe('asynchronous', () => {\n    it('throws later', done => { setTimeout(() => { throw new Error('late boom'); }, 0); setTimeout(done, 80); });\n" +
            "    it('rejects unhandled', async () => { Promise.reject(new Error('unhandled boom')); await new Promise(resolve => setTimeout(resolve, 80)); });\n" +
            "    it('reaches the bridge', async () => expect(await webFront.cppFunction('test.browsers')()).toBeGreaterThan(0));\n});\n");
        await specsOf(['tests/pass.spec.js', 'tests/fail.spec.ts', 'tests/async.spec.js']);
        const failing = await tested();
        const failedNames = failing.report?.failures.map(failure => failure.name);
        assert(failing.error?.exitCode === 1 && failing.report?.status === 'failed' && failing.report.exitCode === 1 && failing.report.total === 7 && failing.report.passed === 3 &&
            failing.report.failed === 3 && failing.report.pending === 1, `A failing run must report exact counts and exit 1: ${failing.error}\n${JSON.stringify(failing.report)}`);
        assert(JSON.stringify(failedNames) === JSON.stringify(['failing fails with a message', 'asynchronous throws later', 'asynchronous rejects unhandled']), `The failed specs must be named in order: ${failedNames}`);
        const messageOf = name => failing.report.failures.find(failure => failure.name.endsWith(name)).messages.map(message => message.message).join('\n');
        assert(/Expected 1 to be 2\./.test(messageOf('fails with a message')) && /late boom/.test(messageOf('throws later')) && /unhandled boom/.test(messageOf('rejects unhandled')),
            `Failure messages must be exact: ${JSON.stringify(failing.report.failures)}`);
        assert(failing.error.message.startsWith('FAILED: 7 specs, 3 failures, 1 pending') && failing.error.message.includes('FAIL failing fails with a message\n  Expected 1 to be 2.') &&
            failing.output.startsWith('.*.F'), `The terminal must show the failures: ${failing.output}\n${failing.error.message}`);
        // A pattern keeps the specs whose full name contains it; one that matches nothing is not a pass.
        const filtered = await tested(['passing']);
        assert(filtered.report?.status === 'passed' && filtered.report.total === 3 && filtered.report.excluded === 4 && /4 filtered out/.test(filtered.text), `A pattern must filter the specs: ${filtered.error}\n${JSON.stringify(filtered.report)}`);
        const unmatched = await tested(['no such spec']);
        assert(unmatched.error?.exitCode === 1 && unmatched.report?.status === 'incomplete' && /No spec matches "no such spec"/.test(unmatched.error.message), `A pattern matching nothing must fail: ${unmatched.error}`);
        // An afterAll that throws is reported with its suite; a stylesheet a spec imports is applied to its page.
        await writeFile('tests/styled.css', '.probe { display: block; width: 37px; }\n');
        await writeFile('tests/suite.spec.js', "import './styled.css';\ndescribe('cleanup', () => {\n    it('passes', () => {});\n    afterAll(() => { throw new Error('afterAll boom'); });\n});\n" +
            "describe('styled', () => {\n    it('applies the imported stylesheet', () => {\n        const probe = document.createElement('div');\n        probe.className = 'probe';\n        document.body.append(probe);\n        expect(getComputedStyle(probe).width).toBe('37px');\n        probe.remove();\n    });\n});\n");
        await specsOf(['tests/suite.spec.js']);
        const suiteFailure = await tested();
        assert(suiteFailure.error?.exitCode === 1 && suiteFailure.report?.status === 'failed' && suiteFailure.report.total === 2 && suiteFailure.report.passed === 2 && suiteFailure.report.failed === 0 &&
            suiteFailure.report.suites.length === 1 && suiteFailure.report.suites[0].name === 'cleanup' && /afterAll boom/.test(suiteFailure.report.suites[0].messages[0].message) &&
            /FAIL cleanup \(suite\)/.test(suiteFailure.error.message), `An afterAll failure must be reported with its suite, and the stylesheet applied: ${suiteFailure.error}\n${JSON.stringify(suiteFailure.report)}`);
        // A spec that does not load fails the run: it is a build error for one that does not compile, a report for one that throws.
        await writeFile('tests/missing.spec.js', "import './absent';\n");
        await specsOf(['tests/pass.spec.js', 'tests/missing.spec.js']);
        const unbuilt = await tested();
        assert((unbuilt.error?.exitCode ?? 1) === 1 && /absent/.test(unbuilt.error.message) && !unbuilt.report, `An unresolved import must fail the build: ${unbuilt.error}`);
        await writeFile('tests/throws.spec.js', "throw new Error('loading boom');\n");
        await specsOf(['tests/throws.spec.js']);
        const unloaded = await tested();
        assert(unloaded.error?.exitCode === 1 && unloaded.report?.status !== 'passed' && /loading boom/.test(unloaded.error.message), `A spec that throws while loading must fail: ${unloaded.error}\n${JSON.stringify(unloaded.report)}`);
        // A time limit and an interruption end a run that does not return, remove the frame and report it.
        const hangingToken = crypto.randomUUID();
        await writeFile('tests/hang.spec.js', `describe('hanging', () => {\n    it('never ends', () => {\n` +
            `        parent.postMessage({hangingSpec: ${JSON.stringify(hangingToken)}}, location.origin);\n` +
            "        return new Promise(() => {});\n    }, 600000);\n});\n");
        await specsOf(['tests/hang.spec.js']);
        const hangingStarted = () => {
            let receive;
            const ready = new Promise(resolve => {
                receive = event => {
                    const frame = document.querySelector('iframe[title="WebFront tests"]');
                    if (event.origin === location.origin && event.source === frame?.contentWindow && event.data?.hangingSpec === hangingToken)
                        resolve();
                };
                window.addEventListener('message', receive);
            });
            return {ready, dispose: () => window.removeEventListener('message', receive)};
        };
        // Wait for the spec itself: removing a merely inserted frame can interrupt its navigation instead of its run.
        await withTimers([60000], async clock => {
            const started = hangingStarted();
            try {
                const hanging = tested(['--timeout', '60'], {}, {expect: 'timeout'});
                await untilReady(started.ready, hanging);
                assert(clock.pending() === 1, 'Only the frame deadline must remain after preparation');
                clock.fire(60000);
                const hung = await hanging;
                assert(hung.error?.exitCode === 124 && hung.report?.status === 'timeout' && /time limit/.test(hung.error.message), `A hanging run must stop at its time limit: ${hung.error}`);
                // It names how far the runner got (#690): every runner file loaded, and the spec that hangs.
                const stage = hung.report.stage;
                assert(stage?.reached === 'specs running' && stage.current === 'hanging never ends' && stage.specs === 0 && stage.missing.length === 0 &&
                    /stage: specs running, in hanging never ends/.test(hung.error.message), `A hanging run must name its stage: ${JSON.stringify(stage)}`);
                assert(!document.querySelector('iframe[title="WebFront tests"]'), 'A timed out run must remove its frame');
            } finally { started.dispose(); }
        });
        const stopTests = interruption();
        const started = hangingStarted();
        try {
            const interrupted = tested([], {signal: stopTests.signal});
            await untilReady(started.ready, interrupted);
            stopTests.abort(new Error('Interrupted'));
            const interruptedRun = await interrupted;
            assert(interruptedRun.error?.exitCode === 130 && interruptedRun.report?.status === 'interrupted' && !document.querySelector('iframe[title="WebFront tests"]'), `An interruption must stop a run: ${interruptedRun.error}`);
        } finally { started.dispose(); }
        // The command must stop even when the bridge read never settles. Wait for the read, not wall time.
        const blockedRead = () => {
            let started;
            const ready = new Promise(resolve => { started = resolve; });
            const bridge = {socket: webFront.socket, cppFunction: name => name === 'webfront.developer.read' ?
                () => { started(); return new Promise(() => {}); } : webFront.cppFunction(name)};
            return {bridge, ready};
        };
        await specsOf(['tests/pass.spec.js']);
        await withTimers([60000], async clock => {
            const blocked = blockedRead();
            const running = tested(['--timeout', '60'], {bridge: blocked.bridge}, {expect: 'timeout'});
            await untilReady(blocked.ready, running);
            clock.fire(60000);
            const result = await running;
            assert(result.error?.exitCode === 124 && result.report?.status === 'timeout', `A blocked bridge must report the preparation timeout: ${result.error}`);
        });
        const blocked = blockedRead();
        const interruptPreparing = interruption();
        const preparingRun = tested([], {bridge: blocked.bridge, signal: interruptPreparing.signal});
        await untilReady(blocked.ready, preparingRun);
        interruptPreparing.abort(new Error('Interrupted'));
        const preparingResult = await preparingRun;
        assert(preparingResult.error?.exitCode === 130 && preparingResult.report?.status === 'interrupted', `An interruption during preparation must end with 130 and a report: ${preparingResult.error}`);
        // macOS 13.3 supports WKWebView, but its WebKit need not provide AbortSignal.any (Safari 17.4).
        const signalAny = Object.getOwnPropertyDescriptor(AbortSignal, 'any');
        Object.defineProperty(AbortSignal, 'any', {configurable: true, value: undefined});
        try {
            const legacyPassing = await tested([], {signal: new AbortController().signal});
            assert(legacyPassing.report?.status === 'passed' && legacyPassing.report.exitCode === 0,
                `A terminal run must work without AbortSignal.any: ${legacyPassing.error}`);
            const alreadyStopped = interruption();
            alreadyStopped.abort(new Error('Interrupted'));
            const legacyStopped = await tested([], {signal: alreadyStopped.signal});
            assert(legacyStopped.error?.exitCode === 130 && legacyStopped.report?.status === 'interrupted',
                `An already aborted signal must report interruption without AbortSignal.any: ${legacyStopped.error}`);
            await withTimers([60000], async clock => {
                const blocked = blockedRead();
                const running = tested(['--timeout', '60'], {bridge: blocked.bridge, signal: new AbortController().signal}, {expect: 'timeout'});
                await untilReady(blocked.ready, running);
                clock.fire(60000);
                const result = await running;
                assert(result.error?.exitCode === 124 && result.report?.status === 'timeout',
                    `The preparation deadline must report timeout without AbortSignal.any: ${result.error}`);
            });
            const legacyStop = interruption();
            const blocked = blockedRead();
            const legacyPreparing = tested([], {bridge: blocked.bridge, signal: legacyStop.signal});
            await untilReady(blocked.ready, legacyPreparing);
            legacyStop.abort(new Error('Interrupted'));
            const legacyInterrupted = await legacyPreparing;
            assert(legacyInterrupted.error?.exitCode === 130 && legacyInterrupted.report?.status === 'interrupted',
                `An interruption during preparation must be reported without AbortSignal.any: ${legacyInterrupted.error}`);
        } finally {
            if (signalAny) Object.defineProperty(AbortSignal, 'any', signalAny);
            else delete AbortSignal.any;
        }
        const withScript = await readManifest();
        await writeFile('webfront.project.json', JSON.stringify({...withScript, scripts: {...withScript.scripts, specs: 'wf test --timeout 120'}}, null, 2));
        await withTimers([60000], async clock => {
            let started;
            const ready = new Promise(resolve => { started = resolve; });
            let reads = 0;
            const bridge = {socket: webFront.socket, cppFunction: name => name === 'webfront.developer.read' ?
                (...args) => {
                    // The first manifest/lock pair belongs to wf run; block preparation of its nested wf test.
                    if (++reads > 2) { started(); return new Promise(() => {}); }
                    return webFront.cppFunction(name)(...args);
                } : webFront.cppFunction(name)};
            const running = execute(['run', '--timeout', '60', 'specs'], {...runContext(), bridge, onReport: () => {}}, {expect: 'timeout'}).then(() => null, error => error);
            await untilReady(ready, running);
            clock.fire(60000);
            const inherited = await running;
            assert(inherited?.exitCode === 124, `wf test must keep the deadline of the script that runs it: ${inherited}`);
        });
        // Each run publishes its own directory, emptied at the end: runs of two sessions never share files.
        const runDirectories = JSON.parse(new TextDecoder().decode(await call('list', '.webfront/developer/test')));
        assert(runDirectories.length > 1 && runDirectories.every(name => /^[0-9a-f-]{36}\/?$/.test(name)), `Each run must have its own directory: ${runDirectories}`);
        for (const name of runDirectories) assert(JSON.parse(new TextDecoder().decode(await call('list', `.webfront/developer/test/${name.replace(/\/$/, '')}`))).length === 0, `The files of a finished run must be removed: ${name}`);
        assert(/--timeout expects whole seconds/.test((await tested(['--timeout', '0'])).error?.message) && /Usage: wf test/.test((await tested(['a', 'b'])).error?.message), 'wf test must check its options');
        // Without a terminal: the result reaches C++ through the bridge and the session ends with the command's status.
        await specsOf(['tests/pass.spec.js', 'tests/fail.spec.ts']);
        const exits = [];
        const sent = await nonInteractive(['test'], {...runContext(), reporter: json => webFront.cppFunction('test.result')(json), onExit: code => exits.push(code)});
        const received = JSON.parse(await webFront.cppFunction('test.lastResult')());
        assert(sent.exitCode === 1 && exits.length === 1 && exits[0] === 1 && received.exitCode === 1 && received.report?.failed === 1 && received.report.total === 4 &&
            received.report.failures[0].name === 'failing fails with a message' && received.output.includes('FAILED: 4 specs, 1 failure'), `A non-interactive failure must reach C++ and end the session with 1: ${JSON.stringify(received)}`);
        await specsOf(['tests/pass.spec.js']);
        await nonInteractive(['test'], {...runContext(), reporter: json => webFront.cppFunction('test.result')(json), onExit: code => exits.push(code)});
        const success = JSON.parse(await webFront.cppFunction('test.lastResult')());
        assert(exits[1] === 0 && success.exitCode === 0 && success.report.status === 'passed', `A non-interactive success must end the session with 0: ${JSON.stringify(success)}`);
        // Four 1500-NUL messages take at least 72000 JSON bytes across output + report, independently of stack format.
        // This crosses the 65535-byte bridge limit with much smaller raw strings and preserves all four failures.
        await writeFile('tests/big.spec.js', "describe('big', () => {\n    for (let index = 0; index < 4; ++index) it('fails with a long message ' + index, () => { throw new Error('\\0'.repeat(1500)); });\n});\n");
        await specsOf(['tests/big.spec.js']);
        await nonInteractive(['test'], {...runContext(), reporter: json => webFront.cppFunction('test.result')(json), onExit: code => exits.push(code)});
        const cut = JSON.parse(await webFront.cppFunction('test.lastResult')());
        assert(exits[2] === 1 && cut.exitCode === 1 && cut.truncated === true && cut.report?.failed === 4 && cut.report.total === 4 && cut.report.failures.length === 4,
            `An oversized result must be cut to cross the bridge: ${JSON.stringify(cut).slice(0, 300)}`);
        exits.splice(2, 1);
        await nonInteractive(['test', '--timeout', 'x'], {...runContext(), reporter: () => { throw new Error('bridge down'); }, onExit: code => exits.push(code)});
        assert(exits[2] === 1, 'A command that fails and a result that cannot be sent must both end non-zero');
        await nonInteractive(['list'], {...runContext(), reporter: () => { throw new Error('bridge down'); }, onExit: code => exits.push(code)});
        assert(exits[3] === 1, 'A result that cannot be sent must not end the session with 0');
        if (part === 'jasmine') throw new Done('wf test passed');
    }
    if (wants('workspace')) {
        await progress('page layout');
        // The layout of the page (#539): the terminal alone, then the interface over the whole window, with the terminal
        // in a floating window behind an icon.
        const until = (predicate, message) => eventually(predicate, message, {attempts: 400});
        const layout = page => {
            const view = page.defaultView, root = page.documentElement;
            const box = selector => page.querySelector(selector).getBoundingClientRect();
            const style = selector => view.getComputedStyle(page.querySelector(selector));
            return {
                state: () => root.getAttribute('data-webfront-workspace'),
                button: () => page.querySelector('.webfront-terminal-toggle'),
                panel: () => page.querySelector('.webfront-terminal-window'),
                bar: () => page.querySelector('.webfront-terminal-bar'),
                box, style,
                viewport: () => ({width: root.clientWidth, height: root.clientHeight}),
                inside: selector => {
                    const rect = box(selector);
                    return rect.left >= 0 && rect.top >= 0 && rect.right <= root.clientWidth + 0.5 && rect.bottom <= root.clientHeight + 0.5;
                },
                fills: selector => {
                    const rect = box(selector);
                    return rect.left === 0 && rect.top === 0 && Math.abs(rect.width - root.clientWidth) < 1 && Math.abs(rect.height - root.clientHeight) < 1;
                },
                // The tab's context menu (#679): its panels, the root first, and the entries of one of them.
                menus: () => [...page.querySelectorAll('.webfront-menu')],
                entries: level => [...(page.querySelectorAll('.webfront-menu')[level]?.querySelectorAll('[role=menuitem]') ?? [])],
                // An absent target is a mistake of the spec, said as such: the probes below press only what is rendered.
                press: (target, init) => {
                    if (!target) throw new Error(`press(${init?.key}): no such element in the menu`);
                    return target.dispatchEvent(new view.KeyboardEvent('keydown', {bubbles: true, cancelable: true, ...init}));
                },
                rightClick: (target, x, y) => {
                    if (!target) throw new Error('rightClick: no such element');
                    return target.dispatchEvent(new view.MouseEvent('contextmenu', {bubbles: true, cancelable: true, button: 2, clientX: x, clientY: y}));
                },
            };
        };
        // Opens the submenu of `group` again: closes an open submenu, then opens the group's. False, for `until` to try again,
        // while the root menu or the submenu is not (or no longer) rendered: a probe presses only what is there.
        const reopenSubmenu = (layoutOf, group) => {
            if (layoutOf.menus().length > 1) {
                const inner = layoutOf.entries(1)[0];
                if (!inner) return false;
                layoutOf.press(inner, {key: 'ArrowLeft'});
            }
            const entry = layoutOf.entries(0)[group];
            if (!entry) return false;
            layoutOf.press(entry, {key: 'ArrowRight'});
            return true;
        };
        // Opens the submenu of `group` until its entries are available: the page is admitted and the menu read its access.
        const availableEntries = async (layoutOf, group) => {
            await until(() => reopenSubmenu(layoutOf, group)
                && layoutOf.entries(1).length > 0 && layoutOf.entries(1).every(entry => entry.getAttribute('aria-disabled') !== 'true'),
            'The inspector entries of an admitted page must be available');
            return layoutOf.entries(1);
        };
        // Opens the submenu of `group` (1: C++ state, 2: TypeScript state) until the menu has read the page's access.
        const inspectorEntries = async (layoutOf, group, expected) => {
            await until(() => reopenSubmenu(layoutOf, group)
                && expected.test(layoutOf.menus()[1]?.querySelector('.webfront-menu-reason')?.textContent ?? ''),
            'The inspector entries must give the reason they are unavailable');
            return layoutOf.entries(1);
        };
        const here = layout(document);
        if (part === 'workspace') {
            // First launch, in a project without an interface: the terminal alone, no icon, no empty preview.
            assert(here.state() === 'terminal', `A project without an interface must open on the terminal: ${here.state()}`);
            assert(here.style('.webfront-terminal-toggle').display === 'none', 'The icon must not be shown without an interface');
            assert(context.preview.hidden && here.style('.webfront-terminal-bar').display === 'none', 'Neither an empty preview nor a window bar must be shown');
            assert(Math.abs(here.box('.webfront-terminal-window').width - here.viewport().width) < 1 && here.style('header').display !== 'none',
                'The terminal must take the width of the window, under the status');
        }
        // The application listens to the keys the way one that uses F9 would: first on its window, while its module runs.
        await writeFile('layout/main.ts', "import {value} from './value'; const seen: string[] = []; Object.assign(window, {seen});"
            + " window.addEventListener('keydown', event => { seen.push((event.ctrlKey ? 'Ctrl+' : '') + event.key); }, true);"
            + " document.getElementById('root').textContent = value;\n");
        if (part === 'workspace') {
            // A first build that fails shows its diagnostic in the terminal: no interface was published, so the page keeps
            // the terminal alone, without the icon or an empty frame, also once wf dev is stopped.
            await writeFile('layout/value.ts', 'export const value = ;\n');
            const failedStop = interruption();
            let failedOutput = '';
            const failedDev = execute(['dev', 'layout/main.ts'], {...context, signal: failedStop.signal,
                write: text => { failedOutput += text; }}).then(() => null, error => error);
            const alone = () => here.state() === 'terminal' && here.style('.webfront-terminal-toggle').display === 'none'
                && here.style('#preview').display === 'none' && here.style('header').display !== 'none';
            try {
                await until(() => /layout\/value.ts:1:/.test(failedOutput), 'The failed first build must be reported in the terminal');
                assert(alone(), `A failed first build must not show an empty interface: ${here.state()}`);
            } finally { failedStop.abort(); }
            assert((await failedDev)?.exitCode === 130 && alone(), 'Stopping wf dev after a failed first build must leave the terminal alone');
            assert(!(await call('list', '.webfront/developer').then(bytes => JSON.parse(new TextDecoder().decode(bytes)))).includes('preview/'),
                'A failed first build must not publish a preview');
        }
        await writeFile('layout/value.ts', "export const value: string = 'layout-one';\n");
        // wf create and wf build do not make an interface to show at the next launch; wf preview does.
        await execute(['build', 'layout/main.ts'], context);
        const listed = async directory => JSON.parse(new TextDecoder().decode(await call('list', directory)));
        if (part === 'workspace') {
            assert(here.state() === 'terminal' && !(await listed('.webfront/developer')).includes('preview/'), 'wf build must not publish a preview');
        }
        // wf preview reads the lock, which the other parts get from wf install.
        if (part === 'workspace') await writeFile('webfront-packages.lock.json', JSON.stringify({format: 1, roots: {}, packages: {}}));
        await execute(['preview', 'layout/main.ts'], context);
        await until(() => context.preview.contentDocument?.getElementById('root')?.textContent === 'layout-one', 'The preview did not mount');
        // The interface appears while the terminal is in use: it fills the window and the terminal stays open over it.
        if (part === 'workspace') await until(() => here.state() === 'floating', `The first preview must leave the terminal open: ${here.state()}`);
        assert(here.state() !== 'terminal' && here.fills('#preview') && here.style('.webfront-terminal-toggle').display !== 'none',
            'A displayed interface must fill the window, with the icon');
        if (part === 'workspace') {
            // This page's own menu: the inspector entries follow what its connection is admitted to.
            // The containers come from the frontend type, known to the test program: a containers() that wrongly answered
            // no window, or no admission, would otherwise run a shorter path and still pass.
            const [secondaryWindow, admitted] = await webFront.cppFunction('test.expectedContainers')();
            const [offeredWindow, offeredAdmission] = await webFront.cppFunction('webfront.inspector.containers')();
            assert(offeredWindow === secondaryWindow && offeredAdmission === admitted,
                `The inspectors must offer what the frontend gives: ${[offeredWindow, offeredAdmission]} instead of ${[secondaryWindow, admitted]}`);
            const tabBox = here.box('.webfront-terminal-toggle');
            here.rightClick(here.button(), tabBox.left + 10, tabBox.top + 10);
            if (!admitted) {
                const entries = await inspectorEntries(here, 1, /trustLoopbackClients/);
                assert(entries.length === 3 && entries.every(entry => entry.getAttribute('aria-disabled') === 'true'),
                    'The inspector entries of a page that is not admitted must be greyed');
                here.press(entries[0], {key: 'Escape'});
                assert(document.activeElement === here.button(), 'Escape in a submenu must give the focus back to the tab');
            } else {
                // The view of an embedded frontend is admitted: its Watches entry opens the inspector (#680, ADR-027 section 8).
                const opened = [];
                const open = window.open;
                window.open = (...args) => { opened.push(args); return null; };
                try {
                    const entries = await availableEntries(here, 1);
                    here.press(entries[2], {key: 'Enter'});
                    const floating = () => document.querySelector('.webfront-inspector-window');
                    await until(() => floating() && !floating().hidden, 'The Watches entry must open the inspector in a floating window');
                    assert(here.menus().length === 0 && here.inside('.webfront-inspector-window'), 'The inspector window must stay inside the page, with the menu closed');
                    const frame = floating().querySelector('iframe');
                    const listed = () => [...(frame.contentDocument?.querySelectorAll('ul.watches li .name') ?? [])].map(item => item.textContent);
                    await until(() => frame.contentDocument?.querySelector('ul.watches'), 'The floating inspector must show the watches');
                    // The frame borrows this page's bridge: it opens no connection and loads no WebFront.js of its own.
                    assert(!Object.hasOwn(frame.contentWindow, 'webFront') && !frame.contentDocument.querySelector('script[src="/WebFront.js"]'),
                        'The inspector\'s frame must not open a connection of its own');
                    // A watch registered while the inspector is open appears, and disappears once removed (ADR-027, section 3).
                    await webFront.cppFunction('test.watch')('integration');
                    await until(() => listed().includes('integration'), `A registered watch must appear in the inspector: ${listed()}`);
                    // Its content unfolds as a tree, read through the bridge of the page that holds the frame (#682): here a
                    // string, which this watch does not let the inspector write.
                    const watched = [...frame.contentDocument.querySelectorAll('ul.watches > li')]
                        .find(item => item.querySelector('.name')?.textContent === 'integration');
                    watched.querySelector('button.toggle').click();
                    await until(() => watched.querySelector('ul.tree li[role="treeitem"] .kind'), 'The watch must unfold its content');
                    const root = watched.querySelector('ul.tree li[role="treeitem"]');
                    assert(root.querySelector('.kind').textContent === 'string' && root.querySelector('.label').textContent === 'integration',
                        `The tree must show the watched string: ${root.textContent}`);
                    assert(root.querySelector('.value').textContent !== '' && !root.querySelector('.value').classList.contains('writable'),
                        `The watched string must be shown, read-only: ${root.textContent}`);
                    // The list that showed it must be the one that loses it: the same document, still shown.
                    const shownDocument = frame.contentDocument, shownList = shownDocument.querySelector('ul.watches');
                    const inShownList = () => [...shownList.querySelectorAll('li .name')].map(item => item.textContent).includes('integration');
                    await webFront.cppFunction('test.unwatch')('integration');
                    await until(() => !inShownList(), `A removed watch must disappear from the inspector: ${listed()}`);
                    assert(shownList.isConnected && frame.isConnected && frame.contentDocument === shownDocument,
                        'The watch must have disappeared from the list that showed it, still in the inspector');
                    // The watches of Life (#723): its grid, 32 strings of 32 characters, shows as a block of square character
                    // cells, one line per row, without label or kind, inside the default window; its Tree button shows the rows
                    // one by one, and Block brings the block back.
                    await webFront.cppFunction('test.watchLife')();
                    await until(() => listed().includes('grid'), `The watches of Life must appear in the inspector: ${listed()}`);
                    const gridItem = () => [...shownList.querySelectorAll(':scope > li')].find(item => item.querySelector('.name')?.textContent === 'grid');
                    gridItem().querySelector('button.toggle').click();
                    const gridBlock = () => gridItem()?.querySelector('ul.tree.block');
                    await until(() => gridBlock()?.querySelectorAll(':scope > li').length === 32, 'The grid of Life must show as a block of 32 lines');
                    const lines = [...gridBlock().querySelectorAll(':scope > li')];
                    assert(lines.every(line => line.textContent.length === 32) && lines[0].textContent.startsWith('.#.')
                        && !gridBlock().querySelector('.label, .kind'), `The block must show the rows alone: ${lines[0]?.textContent}`);
                    const gridBox = gridBlock().getBoundingClientRect();
                    await progress(`Life grid block: ${gridBox.width} x ${gridBox.height} px in a frame of ${frame.contentWindow.innerWidth} x ${frame.contentWindow.innerHeight}`);
                    assert(Math.abs(gridBox.width / gridBox.height - 1) < 0.08,
                        `A grid of 32 by 32 characters must be square: ${gridBox.width} x ${gridBox.height}`);
                    assert(gridBox.left >= 0 && gridBox.right <= frame.contentWindow.innerWidth && gridBox.height <= frame.contentWindow.innerHeight,
                        `The grid of Life must fit in the default window: ${JSON.stringify(gridBox)} in ${frame.contentWindow.innerWidth} x ${frame.contentWindow.innerHeight}`);
                    gridItem().querySelector('button.layout').click();
                    await until(() => !gridBlock() && gridItem().querySelectorAll('ul.tree ul.tree > li .label').length === 32,
                        'The Tree button must show the rows of the grid one by one');
                    gridItem().querySelector('button.layout').click();
                    await until(() => gridBlock()?.querySelectorAll(':scope > li').length === 32, 'The Block button must show the grid as a block again');
                    await webFront.cppFunction('test.unwatchLife')();
                    await until(() => !listed().includes('grid'), `The watches of Life must disappear once removed: ${listed()}`);
                    const detach = floating().querySelector('.webfront-inspector-detach');
                    // An icon named by its action, whether it can detach or not (#722).
                    assert(detach.textContent === '' && detach.querySelector('svg[aria-hidden="true"]')
                        && detach.getAttribute('aria-label') === 'Detach this panel to a window of its own',
                        `Detach must be an icon named by its action: ${detach.outerHTML}`);
                    if (secondaryWindow) {
                        // A frontend that opens windows: Detach moves the panel to a native window with its own proven connection.
                        const views = await webFront.cppFunction('test.views')();
                        assert(detach.getAttribute('aria-disabled') === 'false' && detach.title === detach.getAttribute('aria-label'),
                            `A frontend that opens windows must offer to detach the panel: ${detach.title}`);
                        detach.click();
                        await until(() => floating().hidden, 'A detached panel must leave the floating window');
                        await until(async () => await webFront.cppFunction('test.views')() === views + 1,
                            'The detached inspector must be a secondary window, connected as a proven view');
                        await window.webfrontInspectorHost.saved();
                        const kept = JSON.parse(new TextDecoder().decode(await call('read', '.webfront/developer/inspector-window.json', 0)));
                        assert(kept.detached.includes('cpp.watches'), `The project must remember the detached panel: ${JSON.stringify(kept)}`);
                        assert(await webFront.cppFunction('webfront.inspector.closeWindow')('cpp.watches', window.webfrontInspectorHost.id) === true, 'The panel\'s window must close');
                        assert(await webFront.cppFunction('webfront.inspector.closeWindow')('cpp.watches', window.webfrontInspectorHost.id) === false,
                            'The closed inspector window must be gone');
                        // A closed view's connection ends with its page, which the frontend closes with the window (#702); the
                        // bound only covers a loaded runner.
                        // On failure, the connections as the registry tells them (#681): identifier, flags, path, space, pending counts.
                        await eventually(async () => await webFront.cppFunction('test.views')() === views,
                            async () => `The closed inspector window must disconnect: ${JSON.stringify(
                                await webFront.cppFunction('webfront.inspector.browsers')(0, 200).catch(error => String(error)))}`,
                            {attempts: 1200});
                        window.webfrontInspectorHost.attach('cpp.watches');
                        await window.webfrontInspectorHost.saved();
                    } else {
                        // CEF, or a view without a secondary window: the floating window is the only container, and Detach says why.
                        assert(detach.getAttribute('aria-disabled') === 'true' && /No detached window/.test(detach.title),
                            `Without a detached container, Detach must be greyed with its reason: ${detach.title}`);
                        detach.click();
                        assert(!floating().hidden, 'A greyed Detach must leave the panel in the floating window');
                    }
                    assert(opened.length === 0, 'An embedded view must never open a tab of the inspectors');
                    floating().querySelector('.webfront-inspector-close').click();
                    assert(floating().hidden, 'The inspector window must close');

                    // The Functions entry shows what the application registered (#681, ADR-027 section 7), read through the
                    // bridge of this page: its functions, their calls as they happen, and the rows that a search keeps.
                    await window.webfrontInspectorHost.open('cpp.functions');
                    await until(() => floating() && !floating().hidden, 'The Functions entry must open the inspector in the floating window');
                    const panel = () => floating().querySelector('iframe')?.contentDocument;
                    const functionRows = () => [...(panel()?.querySelector('table.registry')?.querySelectorAll('tbody tr') ?? [])];
                    const names = () => functionRows().map(row => row.children[0].textContent);
                    await until(() => names().includes('test.watch'), () => `The Functions panel must list the application's functions: ${names()}`);
                    assert(!names().some(name => name.startsWith('webfront.')), `WebFront's own functions must be hidden until asked for: ${names()}`);
                    const watchRow = functionRows().find(row => row.children[0].textContent === 'test.watch');
                    assert(watchRow.children[1].textContent === '(a: string) => Promise<void>',
                        `A function must show its TypeScript signature: ${watchRow.children[1].textContent}`);
                    assert(/DeveloperTest\.cpp:\d+$/.test(watchRow.children[8].textContent),
                        `A function must show where it was registered: ${watchRow.children[8].textContent}`);
                    const callsOf = name => Number(functionRows().find(row => row.children[0].textContent === name)?.children[2].textContent);
                    const viewCalls = callsOf('test.views');
                    await webFront.cppFunction('test.views')();
                    await until(() => callsOf('test.views') > viewCalls, 'The Functions panel must follow the calls at its period');
                    const search = panel().querySelector('input[type=search]');
                    search.value = 'test.views';
                    search.dispatchEvent(new Event('input'));
                    assert(names().length === 1 && names()[0] === 'test.views', `The search must keep the functions it finds: ${names()}`);
                    assert(opened.length === 0, 'An embedded view must never open a tab of the inspectors');
                    floating().querySelector('.webfront-inspector-close').click();
                    assert(floating().hidden, 'The inspector window must close');

                    // The Bridge entry shows the state of the bridge in the page of the interface (#684, ADR-027 section 8): the
                    // attached panel reads it in this page, and a detached one reads what this page publishes to C++.
                    const interfaceBridge = context.preview.contentWindow.webFront ?? webFront;
                    assert(webFront.probe === null && interfaceBridge.probe === null, 'A bridge that no inspector reads must record nothing');
                    await window.webfrontInspectorHost.open('typescript.bridge');
                    await until(() => floating() && !floating().hidden, 'The Bridge entry must open the inspector in the floating window');
                    const field = index => panel()?.querySelectorAll('dl.bridge dd')[index]?.textContent ?? '';
                    await until(() => field(1) === 'resolved', () => `The Bridge panel must tell that ready is resolved: ${field(1)}`);
                    assert(field(2) === 'linked', `The Bridge panel must tell the connection: ${field(2)}`);
                    assert(interfaceBridge.probe !== null, 'The bridge of the interface must be followed while the panel reads');
                    const tableRows = index => [...(panel()?.querySelectorAll('table.registry')[index]?.querySelectorAll('tbody tr') ?? [])]
                        .map(row => [...row.children].map(cell => cell.textContent));
                    // A call that C++ does not answer yet is pending, then gone; a rejected one is shown with its reason.
                    // C++ answers test.hold only once test.letGo was called: the call stays pending for as long as the panel needs.
                    const held = interfaceBridge.cppFunction('test.hold')();
                    try {
                        await until(() => tableRows(0).some(row => row[0] === 'test.hold'), () => `A pending call must be shown: ${JSON.stringify(tableRows(0))}`);
                    } finally { await interfaceBridge.cppFunction('test.letGo')(); }
                    await held;
                    await until(() => !tableRows(0).some(row => row[0] === 'test.hold'), 'An answered call must leave the pending calls');
                    await interfaceBridge.cppFunction('test.noSuchFunction')().catch(() => {});
                    const rejected = () => tableRows(1).find(row => row[1] === 'test.noSuchFunction');
                    await until(rejected, () => `A rejected Promise must be shown: ${JSON.stringify(tableRows(1))}`);
                    assert(/^webfront\.notFound: /.test(rejected()[2]), `A rejection must be shown with its reason: ${rejected()[2]}`);
                    if (secondaryWindow) {
                        // Detached in a native window, the panel reads the relay for this page: its first read asks this page to
                        // publish, which proves that it named this page and reached C++. The window's document is not reachable
                        // from here; what it reads is checked below through the same relay.
                        assert(!window.webfrontInspectorHost.bridgePublishing, 'A page must not publish while no detached panel reads');
                        const views = await webFront.cppFunction('test.views')();
                        floating().querySelector('.webfront-inspector-detach').click();
                        await until(() => floating().hidden, 'A detached Bridge panel must leave the floating window');
                        await until(async () => await webFront.cppFunction('test.views')() === views + 1, 'The detached Bridge panel must be a proven view');
                        await until(() => window.webfrontInspectorHost.bridgePublishing,
                            'The detached Bridge panel must read the state of this page, which then publishes it');
                        await webFront.cppFunction('webfront.inspector.closeWindow')('typescript.bridge', window.webfrontInspectorHost.id);
                        window.webfrontInspectorHost.attach('typescript.bridge');
                        await window.webfrontInspectorHost.saved();
                        await until(rejected, 'The Bridge panel attached again must show the rejection');
                    }
                    // Detached, the panel reads the relay: this page publishes once a reader asks, and the state is the same.
                    const {readPublishedState} = await import(`${location.origin}/webfront/developer/environment/inspector.mjs`);
                    let relayed = null;
                    await until(async () => (relayed = await readPublishedState(webFront, window.webfrontInspectorHost.id))?.state,
                        () => `The page must publish the state of its bridge for a detached panel: ${JSON.stringify(relayed)}`);
                    const attachedRejections = tableRows(1).map(row => [row[1], row[2]]).sort();
                    const relayedRejections = relayed.state.rejections.map(rejection => [rejection.name, rejection.reason]).sort();
                    assert(JSON.stringify(relayedRejections) === JSON.stringify(attachedRejections),
                        `A detached panel must read the state that the attached one shows: ${JSON.stringify(relayedRejections)} instead of ${JSON.stringify(attachedRejections)}`);
                    assert(relayed.state.ready.state === 'resolved' && relayed.state.connection === field(2) && relayed.source && relayed.published,
                        `The relayed state must tell ready and the connection: ${JSON.stringify(relayed)}`);
                    assert(`${relayed.state.page.label} (${relayed.state.page.path})` === field(0), `Both must name the same page: ${field(0)}`);
                    floating().querySelector('.webfront-inspector-close').click();
                    assert(floating().hidden, 'The inspector window must close');
                } finally { window.open = open; }
            }
            assert(here.menus().length === 0, 'The menu must be closed');
        }

        // Launching again: the bootstrap page of the same project, in a window of its own size.
        const relaunched = document.createElement('iframe');
        relaunched.style.cssText = 'position:fixed;left:0;top:0;width:900px;height:600px;border:0;z-index:2147483647;background:#141821';
        relaunched.src = location.pathname;
        document.body.append(relaunched);
        await bootstrapped(() => relaunched.contentDocument, 'The relaunched page');
        const again = layout(relaunched.contentDocument);
        const page = relaunched.contentDocument, pagePreview = page.getElementById('preview');
        assert(again.state() === 'interface', `A project with an interface must open on it: ${again.state()}`);
        await until(() => pagePreview.contentDocument?.getElementById('root')?.textContent === 'layout-one', 'The existing interface was not loaded');
        assert(again.fills('#preview') && again.style('header').display === 'none', 'The interface must fill the whole window');
        assert(again.style('.webfront-terminal-window').display === 'none', 'The terminal must not be displayed, so that nothing of it is left painted');
        const button = again.button(), icon = again.box('.webfront-terminal-toggle');
        assert(button.tagName === 'BUTTON' && button.getAttribute('aria-expanded') === 'false' && /terminal/i.test(button.getAttribute('aria-label'))
            && button.getAttribute('aria-controls') === again.panel().id, 'The icon must be a named button that controls the terminal window');
        const tab = again.box('.webfront-terminal-tab');
        assert(button.querySelector('svg') && icon.width >= 44 && icon.height >= 44 && icon.top <= 96 && Math.round(icon.right) === again.viewport().width
            && Math.round(tab.right) === again.viewport().width && tab.width < icon.width,
            `The icon must be a large enough target against the right edge: ${JSON.stringify(icon)}`);
        assert(button.dataset.status === 'idle' && again.style('.webfront-terminal-status').height === '2px', `The tab must show that nothing runs: ${button.dataset.status}`);
        assert(page.elementFromPoint(icon.left + icon.width / 2, icon.top + icon.height / 2)?.closest('button') === button, 'The icon must stay over the interface');
        assert(page.activeElement === pagePreview, 'The keys must go to the interface while the terminal is collapsed');
        const session = page.querySelector('#terminal .xterm');
        assert(session, 'The terminal must be mounted while it is collapsed');
        const sessionText = () => page.querySelector('#terminal .xterm-rows')?.textContent ?? '';
        // A collapsed window is not displayed (display: none, so that nothing of it stays painted, #747): xterm.js draws
        // its rows once it is open, so the terminal is opened to read them and collapsed again.
        button.click();
        assert(again.state() === 'floating', 'The icon must open the terminal');
        // The prompt is in the terminal's buffer once the page says it is ready (mount writes it before returning), but
        // xterm.js draws its rows at the page's next animation frames, which a loaded runner can hold back for more than
        // the 10 s of until (#729): the drawing gets the bound of a launch, and a failure says whether frames still come.
        await eventually(() => sessionText().includes('>'), async () => {
            const frame = await Promise.race([new Promise(resolve => page.defaultView.requestAnimationFrame(() => resolve('came'))),
                delay(1000).then(() => 'did not come in 1 s')]);
            return `The terminal must have its prompt in ${bootstrapLimitMs / 1000} s; its rows: ${JSON.stringify(sessionText())}, `
                + `visibility: ${page.visibilityState}, an animation frame ${frame}`;
        }, {attempts: bootstrapLimitMs / 100, every: 100});
        const before = sessionText();
        page.querySelector('.webfront-terminal-close').click();
        assert(again.state() === 'interface' && page.activeElement === pagePreview, 'The terminal must collapse again');

        // The tab's context menu (#679): a right click opens it beside the tab, inside the window, with the focus on its
        // first entry and without opening the terminal.
        assert(button.getAttribute('aria-haspopup') === 'menu', 'The tab must announce its menu');
        assert(!again.rightClick(button, icon.left + icon.width / 2, icon.top + icon.height / 2), 'The browser\'s own menu must not open on the tab');
        assert(again.menus().length === 1 && again.menus()[0].querySelector('[role=menu]'), 'A right click on the tab must open its menu');
        assert(again.entries(0).map(entry => entry.firstChild.textContent).join() === 'Terminal,C++ state,TypeScript state',
            `The menu must offer the terminal and the inspectors: ${again.entries(0).map(entry => entry.textContent)}`);
        // Compact for a mouse (#723): entries of 24 to 32 px, never less than 24 px (WCAG 2.2, 2.5.8), and 44 px again under a
        // coarse pointer; each is the element a pointer finds at its centre.
        const coarse = page.defaultView.matchMedia('(pointer: coarse)').matches;
        const entryBoxes = () => again.entries(0).map(entry => entry.getBoundingClientRect());
        assert(again.inside('.webfront-menu') && entryBoxes().every(box => box.width >= 24
            && (coarse ? box.height >= 44 : box.height >= 24 && box.height <= 32)),
        `The menu must stay inside the window, with compact targets of 24 px at least: ${JSON.stringify(entryBoxes().map(box => box.height))}`);
        assert(again.entries(0).every((entry, index) => {
            const box = entryBoxes()[index];
            return page.elementFromPoint(box.left + box.width / 2, box.top + box.height / 2)?.closest('[role=menuitem]') === entry;
        }), 'Each entry of the menu must be reachable by the pointer');
        assert(page.activeElement === again.entries(0)[0] && again.state() === 'interface', 'The menu must take the focus, and leave the terminal collapsed');
        // The arrows move in the menu and open a submenu. This page is a frame of the test page: its connection is not
        // the proven view, so no container is admitted and the entries say how to admit one.
        again.press(again.entries(0)[0], {key: 'ArrowDown'});
        assert(page.activeElement === again.entries(0)[1], 'The down arrow must move to the next entry');
        const [, framedHost] = await relaunched.contentWindow.webFront.cppFunction('webfront.inspector.containers')();
        assert(framedHost === false, 'A frame of the page is not admitted to the inspectors');
        const cppEntries = await inspectorEntries(again, 1, /trustLoopbackClients/);
        assert(cppEntries.map(entry => entry.firstChild.textContent).join() === 'Functions,Browsers and tasks,Watches'
            && cppEntries.every(entry => entry.getAttribute('aria-disabled') === 'true' && /trustLoopbackClients/.test(entry.title)),
            'The entries of a page that is not admitted must be greyed with their reason');
        assert(page.activeElement === cppEntries[0] && again.inside('.webfront-menu[data-level="1"]'), 'The submenu must take the focus, inside the window');
        again.press(cppEntries[0], {key: 'Enter'});
        assert(again.menus().length === 2 && again.state() === 'interface', 'An unavailable entry must do nothing');
        again.press(cppEntries[0], {key: 'ArrowLeft'});
        assert(again.menus().length === 1 && page.activeElement === again.entries(0)[1], 'The left arrow must close the submenu');
        const tsEntries = await inspectorEntries(again, 2, /trustLoopbackClients/);
        assert(tsEntries.map(entry => entry.firstChild.textContent).join() === 'Packages,Bridge', 'The TypeScript state must offer its panels');
        again.press(tsEntries[1], {key: 'Escape'});
        assert(again.menus().length === 0 && page.activeElement === button, 'Escape in a submenu must close the whole menu and give the focus back to the tab');
        // The Menu key and Shift+F10 open it from the keyboard; its Terminal entry opens the terminal.
        again.press(button, {key: 'ContextMenu'});
        assert(again.menus().length === 1 && page.activeElement === again.entries(0)[0], 'The Menu key must open the menu on the tab');
        again.press(page.activeElement, {key: 'Escape'});
        again.press(button, {key: 'F10', shiftKey: true});
        assert(again.menus().length === 1, 'Shift+F10 must open the menu on the tab');
        // With the mouse: a click on an entry with a submenu opens it, a press elsewhere closes the menu.
        again.entries(0)[1].dispatchEvent(new page.defaultView.MouseEvent('click', {bubbles: true, cancelable: true, button: 0}));
        assert(again.menus().length === 2 && again.entries(1).length === 3, 'A click on C++ state must open its submenu');
        page.body.dispatchEvent(new page.defaultView.PointerEvent('pointerdown', {bubbles: true, cancelable: true, pointerType: 'mouse'}));
        assert(again.menus().length === 0, 'A press outside the menu must close it');
        again.press(button, {key: 'F10', shiftKey: true});
        assert(again.menus().length === 1, 'Shift+F10 must open the menu again');
        again.press(again.entries(0)[0], {key: 'Enter'});
        assert(again.menus().length === 0 && again.state() === 'floating' && again.panel().contains(page.activeElement),
            'The Terminal entry must open the terminal and give it the keys');
        page.querySelector('.webfront-terminal-close').click();
        assert(again.state() === 'interface' && page.activeElement === pagePreview && sessionText() === before,
            'The terminal opened from the menu must collapse as before');
        // Closed, the menu takes no key from the interface.
        again.press(pagePreview.contentDocument.body, {key: 'Escape'});
        again.press(pagePreview.contentDocument.body, {key: 'ArrowDown'});
        assert(again.menus().length === 0 && again.state() === 'interface' && pagePreview.contentWindow.seen.join() === 'Escape,ArrowDown',
            `A closed menu must leave the keys to the interface: ${pagePreview.contentWindow.seen}`);
        pagePreview.contentWindow.seen.length = 0;

        button.click();
        assert(again.state() === 'floating' && button.getAttribute('aria-expanded') === 'true', 'A click on the icon must open the terminal');
        const dialog = again.panel();
        assert(dialog.getAttribute('role') === 'dialog' && dialog.getAttribute('aria-modal') === 'false' && dialog.getAttribute('aria-label'),
            'The terminal window must be a named, non-modal dialog');
        assert(again.style('.webfront-terminal-window').display !== 'none' && again.inside('.webfront-terminal-window') && again.fills('#preview'),
            'The terminal window must float inside the window, over the full-size interface');
        assert(dialog.contains(page.activeElement), 'The opened terminal must take the keys');
        assert(page.querySelector('#terminal .xterm') === session && sessionText() === before, 'Opening must show the same session');
        // The interface stays in its frame, the terminal window in the page: the frame remains the only boundary.
        assert(dialog.ownerDocument === page && !dialog.contains(pagePreview) && pagePreview.contentDocument.querySelector('.webfront-terminal-window, .webfront-terminal-toggle') === null,
            'The terminal window must not enter the application frame');

        // Moving with the keyboard and the pointer stays inside the window.
        const bar = again.bar();
        const key = (target, init) => target.dispatchEvent(new (target.ownerDocument ?? target.document).defaultView.KeyboardEvent('keydown', {bubbles: true, cancelable: true, ...init}));
        const left = () => again.box('.webfront-terminal-window').left, top = () => again.box('.webfront-terminal-window').top;
        const startLeft = left();
        bar.focus();
        key(bar, {key: 'ArrowLeft'});
        assert(left() === startLeft - 16, `An arrow key must move the terminal window: ${startLeft} -> ${left()}`);
        for (let count = 0; count < 100; ++count) { key(bar, {key: 'ArrowLeft'}); key(bar, {key: 'ArrowUp'}); }
        assert(left() === 0 && top() === 0 && again.inside('.webfront-terminal-window'), 'Keyboard moves must stop at the edges of the window');
        const startWidth = again.box('.webfront-terminal-window').width;
        key(bar, {key: 'ArrowLeft', shiftKey: true});
        assert(again.box('.webfront-terminal-window').width === startWidth - 16, 'Shift with an arrow key must resize the terminal window');
        const pointer = (type, x, y) => bar.dispatchEvent(new page.defaultView.PointerEvent(type, {bubbles: true, cancelable: true, button: 0, pointerId: 1, clientX: x, clientY: y}));
        pointer('pointerdown', 20, 10);
        pointer('pointermove', 120, 110);
        assert(left() === 100 && top() === 100, `Dragging the bar must move the terminal window: ${left()},${top()}`);
        pointer('pointermove', 5000, 5000);
        pointer('pointerup', 5000, 5000);
        assert(again.inside('.webfront-terminal-window') && again.box('.webfront-terminal-window').right > again.viewport().width - 1, 'A drag must stay inside the window');
        pointer('pointermove', 0, 0);
        assert(left() > 0, 'A released bar must not follow the pointer');
        // The unproven bootstrap frame can move its terminal, and its project writes are refused.
        const framePlace = {x: left(), y: top()};
        const placePath = '.webfront/developer/terminal-window.json';
        const frameWrite = await failure(relaunched.contentWindow.webFront.cppFunction('webfront.developer.begin')(placePath, false));
        assert(frameWrite?.code === 'webfront.inspector.denied', 'An unproven bootstrap frame must not publish its terminal place');

        // Move the proven main view's terminal and check that a later session will read its place.
        if (here.state() === 'interface') here.button().click();
        for (let count = 0; count < 100; ++count) {
            key(here.bar(), {key: 'ArrowLeft'});
            key(here.bar(), {key: 'ArrowUp'});
        }
        key(here.bar(), {key: 'ArrowRight'});
        key(here.bar(), {key: 'ArrowDown'});
        const mainPlace = here.box('.webfront-terminal-window');
        const place = async () => { try { return JSON.parse(new TextDecoder().decode(await readFile(placePath))); } catch { return null; } };
        await until(async () => (await place())?.x === mainPlace.x, 'The place of the proven view must be remembered in the project');
        const remembered = await place();
        assert(remembered.format === 1 && remembered.width === mainPlace.width, `The size must be remembered too: ${JSON.stringify(remembered)}`);

        // A smaller window keeps the icon and the terminal window; the remembered place comes back with the room.
        const columns = () => Math.round(page.querySelector('#terminal .xterm-screen')?.getBoundingClientRect().width ?? 0);
        const wideScreen = columns();
        // This window gets no rendering frames under the test (no requestAnimationFrame callback, hence no resize event
        // and no ResizeObserver notification): the test sends the event the browser sends.
        const resize = (width, height) => {
            relaunched.style.width = `${width}px`;
            relaunched.style.height = `${height}px`;
            page.defaultView.dispatchEvent(new page.defaultView.Event('resize'));
        };
        resize(280, 140);
        assert(again.viewport().width === 280 && again.box('.webfront-terminal-window').right <= 280.5, `The terminal window must follow a smaller window: ${again.panel().style.cssText}`);
        assert(again.inside('.webfront-terminal-window') && again.inside('.webfront-terminal-toggle'), 'A small window must keep the icon and the terminal window');
        await until(() => columns() < wideScreen, 'xterm.js must be fitted to a smaller terminal window');
        resize(900, 600);
        await until(() => left() === framePlace.x && top() === framePlace.y, 'A window enlarged again must give the terminal window its place back');
        await until(() => columns() === wideScreen, 'xterm.js must be fitted to the terminal window again');

        // The close button and the shortcut collapse and open it, wherever the focus is.
        page.querySelector('.webfront-terminal-close').click();
        assert(again.state() === 'interface' && page.activeElement === pagePreview, 'Collapsing must give the keys back to the interface');
        // A collapsed window is not displayed (display: none, nothing of it stays painted): its size is read once it is open again.
        key(pagePreview.contentDocument.body, {key: 'F9'});
        assert(again.state() === 'floating', 'F9 in the interface must open the terminal');
        assert(columns() === wideScreen, 'A collapsed terminal must keep its size');
        // The application's capture listener on its window, installed by its own script, does not get the shortcut.
        assert(Array.isArray(pagePreview.contentWindow.seen) && pagePreview.contentWindow.seen.length === 0,
            `The shortcut must not reach the application: ${pagePreview.contentWindow.seen}`);
        key(page.querySelector('#terminal .xterm-helper-textarea'), {key: 'F9'});
        assert(again.state() === 'interface', 'F9 in the terminal must collapse it');
        key(pagePreview.contentDocument.body, {key: 'F9', ctrlKey: true});
        assert(pagePreview.contentWindow.seen.join() === 'Ctrl+F9', `Another key combination must reach the application: ${pagePreview.contentWindow.seen}`);
        assert(again.state() === 'interface', 'Another key combination must be left to the interface');
        // The focus may be in a frame that the interface embeds, at any depth, added after its load: keys do not leave
        // the document that has it.
        const embed = async parent => {
            const inner = parent.createElement('iframe');
            const loaded = new Promise(resolve => inner.addEventListener('load', resolve, {once: true}));
            inner.srcdoc = '<!doctype html><body><input>';
            parent.body.append(inner);
            await loaded;
            return inner;
        };
        const inner = await embed(pagePreview.contentDocument);
        const innermost = await embed(inner.contentDocument);
        await delay(0);  // the observers of added frames have run
        inner.contentDocument.querySelector('input').focus();
        key(inner.contentDocument.querySelector('input'), {key: 'F9'});
        assert(again.state() === 'floating', 'F9 in a frame of the interface must open the terminal');
        key(innermost.contentDocument.querySelector('input'), {key: 'F9'});
        assert(again.state() === 'interface', 'F9 in a nested frame of the interface must collapse the terminal');
        // A frame that loads another document keeps the shortcut.
        const reloaded = new Promise(resolve => inner.addEventListener('load', resolve, {once: true}));
        inner.srcdoc = '<!doctype html><body><button>again</button>';
        await reloaded;
        key(inner.contentDocument.querySelector('button'), {key: 'F9'});
        assert(again.state() === 'floating', 'F9 must work in a frame of the interface that loaded another document');
        key(pagePreview.contentDocument.body, {key: 'F9'});
        assert(again.state() === 'interface', 'F9 in the interface must collapse the terminal again');
        inner.remove();

        // wf dev with the terminal collapsed: the full-window interface reloads and shows the build diagnostics.
        const devStop = interruption();
        let devOutput = '';
        await withTimers([750], async clock => {
            const poll = async () => {
                await until(() => clock.pending() > 0, 'Dev polling deadline was not armed');
                clock.fire(750);
            };
            const shows = text => () => pagePreview.contentDocument?.getElementById('root')?.textContent === text;
            const devResult = execute(['dev', 'layout/main.ts'], {...context, preview: pagePreview, signal: devStop.signal,
                write: text => { devOutput += text; }}).then(() => null, error => error);
            try {
                await until(() => /Preview ready/.test(devOutput) && shows('layout-one')(), 'wf dev did not start');
                await writeFile('layout/value.ts', "export const value: string = 'layout-two';\n");
                await poll();
                try {
                    await until(shows('layout-two'), 'wf dev must reload the full-window interface');
                } catch (error) {
                    throw new Error(`${error.message}; preview=${pagePreview.contentWindow.location.href}; `
                        + `readyState=${pagePreview.contentDocument?.readyState}; root=${pagePreview.contentDocument?.getElementById('root')?.textContent}; `
                        + `status=${button.dataset.status}; wf dev output:\n${devOutput}`);
                }
                assert(again.state() === 'interface' && again.fills('#preview'), 'A reload must leave the terminal collapsed');
                await until(() => button.dataset.status === 'ready', `The tab must show that wf dev watches: ${button.dataset.status}`);
                assert(/wf dev is watching/.test(button.getAttribute('aria-label')), 'The tab must name the state of wf dev');
                // The interface of a new document still gets the shortcut.
                key(pagePreview.contentDocument.body, {key: 'F9'});
                assert(again.state() === 'floating', 'F9 must work in a reloaded interface');
                assert(pagePreview.contentWindow.seen.length === 0, `The shortcut must not reach a reloaded application: ${pagePreview.contentWindow.seen}`);
                key(pagePreview.contentDocument.body, {key: 'F9'});
                await writeFile('layout/value.ts', 'export const value = ;\n');
                await poll();
                await until(() => pagePreview.contentDocument?.getElementById('webfront-build-diagnostics'), 'A failed build must show its diagnostic in the interface');
                assert(button.dataset.status === 'failed' && /the last build failed/.test(button.getAttribute('aria-label')) && again.style('.webfront-terminal-status').transform !== 'none',
                    `The tab must show a failed build while the terminal is collapsed: ${button.dataset.status}`);
                assert(again.state() === 'interface' && shows('layout-two')() && /layout\/value.ts:1:/.test(pagePreview.contentDocument.getElementById('webfront-build-diagnostics').textContent),
                    'The diagnostic must cover the last interface built, with the terminal collapsed');
                const overlay = pagePreview.contentDocument.getElementById('webfront-build-diagnostics').getBoundingClientRect();
                assert(page.elementFromPoint(icon.left + icon.width / 2, icon.top + icon.height / 2)?.closest('button') === button && overlay.width > 0,
                    'The icon must stay over the diagnostic');
            } finally { devStop.abort(); }
            assert((await devResult)?.exitCode === 130, 'An interruption must stop dev with exit code 130');
        });
        assert(button.dataset.status === 'idle', `The tab must show that wf dev stopped: ${button.dataset.status}`);
        // A failed build keeps the last interface published: the next launch still opens on it.
        assert((await listed('.webfront/developer/preview')).includes('index.html'), 'A failed build must keep the published interface');
        relaunched.remove();

        // The session behind the icon, with a terminal this test can type in: a page that mounts it with a preview frame.
        const sessionFrame = document.createElement('iframe');
        sessionFrame.style.cssText = 'position:fixed;left:0;top:0;width:900px;height:600px;border:0;z-index:2147483647;background:#141821';
        sessionFrame.src = '/fixtures/session.html';
        document.body.append(sessionFrame);
        await until(() => sessionFrame.contentWindow?.session, 'The session page did not load');
        const other = await sessionFrame.contentWindow.session;
        const otherPage = sessionFrame.contentDocument, otherPreview = otherPage.createElement('iframe');
        otherPreview.id = 'preview';
        otherPreview.hidden = true;
        otherPage.body.append(otherPreview);
        // An application that uses F9 names another shortcut in its manifest: this page reads it when it opens.
        const plainManifest = new TextDecoder().decode(await readFile('webfront.project.json'));
        await writeFile('webfront.project.json', JSON.stringify({...JSON.parse(plainManifest), developer: {terminalShortcut: 'Ctrl+Shift+F9'}}));
        const mounted = await other.runtime.mount({bridge: other.bridge, config, terminal: otherPage.getElementById('terminal'), preview: otherPreview, onExit: () => {}});
        await writeFile('webfront.project.json', plainManifest);
        const {terminal, editor, workspace} = mounted;
        const there = layout(otherPage);
        assert(workspace && there.state() === 'interface' && workspace.state === 'interface', `The mounted page must open on the interface: ${there.state()}`);
        // The page installs the shortcut in the interface once its document is loaded.
        await until(() => otherPreview.contentDocument?.getElementById('root') && otherPreview.contentDocument.readyState === 'complete',
            'The mounted page must load the interface');
        const received = [];
        otherPreview.contentDocument.addEventListener('keydown', event => received.push(event.key));
        const untouched = key(otherPreview.contentDocument.body, {key: 'F9'});
        assert(untouched && received.join() === 'F9' && there.state() === 'interface', `F9 must reach an application whose project names another shortcut: ${received}, ${there.state()}`);
        const taken = key(otherPreview.contentDocument.body, {key: 'F9', ctrlKey: true, shiftKey: true});
        assert(!taken && received.join() === 'F9' && there.state() === 'floating', `The project's shortcut must open the terminal: ${there.state()}`);
        assert(otherPreview.contentWindow.seen.join() === 'F9', `The application must get F9 and not the project's shortcut: ${otherPreview.contentWindow.seen}`);
        key(otherPage.querySelector('#terminal .xterm-helper-textarea'), {key: 'F9', ctrlKey: true, shiftKey: true});
        assert(there.state() === 'interface', 'The project\'s shortcut must collapse the terminal');
        const toggleButton = otherPage.querySelector('.webfront-terminal-toggle');
        assert(workspace.shortcut === 'Ctrl+Shift+F9' && /Ctrl\+Shift\+F9/.test(toggleButton.title) && toggleButton.getAttribute('aria-keyshortcuts') === 'Control+Shift+F9',
            `The icon must name the project's shortcut: ${toggleButton.title}`);
        // The place remembered by the other page is the one of the project.
        assert(Math.round(parseFloat(there.panel().style.left)) === remembered.x, 'The remembered place must be the project\'s');  // collapsed: not displayed, its place is its style
        // A second terminal in the page leaves its layout alone.
        const second = otherPage.createElement('div');
        second.style.cssText = 'width:320px;height:120px';
        otherPage.body.append(second);
        const plain = await other.runtime.mount({bridge: other.bridge, config, terminal: second, preview: otherPreview, onExit: () => {}});
        assert(!plain.workspace && otherPage.querySelectorAll('.webfront-terminal-toggle').length === 1, 'A page must have one layout');
        plain.terminal.dispose();
        second.remove();
        const rendered = () => new Promise(resolve => terminal.write('', resolve));
        const screen = () => {
            const lines = [];
            for (let index = 0; index < terminal.buffer.active.length; ++index) lines.push(terminal.buffer.active.getLine(index).translateToString(true));
            return lines.join('\n');
        };
        workspace.open();
        assert(there.state() === 'floating', 'The terminal must open');
        await until(() => terminal.cols > 20, 'The terminal must be fitted to its window');
        terminal.input('echo layout kept\r');
        await editor.whenIdle();
        terminal.input('echo par');
        await rendered();
        const size = [terminal.cols, terminal.rows];
        workspace.toggle();
        await delay(100);
        assert(there.state() === 'interface' && terminal.cols === size[0] && terminal.rows === size[1], `Collapsing must not resize the terminal: ${terminal.cols}x${terminal.rows}`);
        assert(editor.line === 'echo par', 'Collapsing must keep the line being typed');
        workspace.toggle();
        assert(otherPage.activeElement === terminal.textarea, 'Opening must give the keys to the terminal');
        terminal.input('tial\r');
        await editor.whenIdle();
        await rendered();
        assert(/^layout kept$/m.test(screen()) && /^partial$/m.test(screen()), `The session must keep its output: ${screen()}`);
        assert(editor.history.slice(-2).join('|') === 'echo layout kept|echo partial', `The session must keep its history: ${editor.history.slice(-2)}`);
        // A command keeps running while the terminal is collapsed and opened again.
        const commandState = tag => webFront.cppFunction('test.command')(tag);
        terminal.input('wait layout\r');
        await until(async () => (await commandState('layout')) === 'running', 'The command did not start');
        workspace.close();
        await delay(150);
        assert(there.state() === 'interface' && (await commandState('layout')) === 'running' && editor.busy, 'Collapsing must not interrupt a running command');
        assert(toggleButton.dataset.status === 'running' && workspace.status === 'running' && /a command is running/.test(toggleButton.getAttribute('aria-label')),
            `The tab must show a running command while the terminal is collapsed: ${toggleButton.dataset.status}`);
        workspace.open();
        assert((await commandState('layout')) === 'running', 'Opening must not interrupt a running command');
        // The Stop button of the floating window (#721): in its bar, before the close button, while a command runs.
        const stop = mounted.stop;
        assert(stop.parentNode === workspace.bar && stop.nextSibling === otherPage.querySelector('.webfront-terminal-close') && !stop.hidden && !stop.disabled
            && there.box('.webfront-terminal-stop').width > 0, `The Stop button must show in the window's bar while a command runs: ${stop.parentNode?.className}`);
        assert(Math.round(there.box('.webfront-terminal-stop').top) >= Math.round(there.box('.webfront-terminal-bar').top)
            && Math.round(there.box('.webfront-terminal-stop').bottom) <= Math.round(there.box('.webfront-terminal-bar').bottom), 'The Stop button must be inside the bar');
        terminal.input('ignored');
        stop.click();
        assert(stop.disabled && otherPage.activeElement === terminal.textarea, 'An interrupted command must disable the button and leave the keys in the terminal');
        await editor.whenIdle();
        await rendered();
        await until(async () => (await commandState('layout')) === 'cancelled', 'The Stop button must reach the command');
        assert(stop.hidden && editor.status === 130 && editor.line === '', `The Stop button must interrupt the command with 130, drop the keys typed after it and hide: ${editor.status} ${editor.line}`);
        assert(toggleButton.dataset.status === 'idle', `The tab must show that the command ended: ${toggleButton.dataset.status}`);
        assert(/waiting layout/.test(screen()) && /^Interrupted$/m.test(screen()) && /^layout kept$/m.test(screen()),
            'The Stop button must reach the command, in the same session');
        await mounted.workspace.placeSaved();
        terminal.dispose();
        sessionFrame.remove();
        if (part === 'workspace') throw new Done('Page layout: terminal alone, full-window interface, floating terminal passed');
    }
    if (wants('terminal')) {
        // The completions below name a script and a file that the `scripts` part creates in a single-session run.
        if (part === 'terminal') {
            for (const path of ['tools/gen.ts', 'tools/jsx.tsx', 'tools/coop.mjs']) await writeFile(path, scripts[path]);
            await writeFile('webfront.project.json', JSON.stringify({...manifest, scripts: {gen: 'tools/gen.ts', jsx: 'tools/jsx.tsx', coop: 'tools/coop.mjs'}}, null, 2));
        }
        await progress('terminal and sessions');
        // The terminal: the application's C++ commands, run in this browser's session.
        assert(JSON.stringify([...runtime.builtinNames].sort()) === JSON.stringify([...runtime.reservedNames].sort()),
            `The terminal's own commands must be the names reserved to it: ${runtime.builtinNames}`);
        const cppCommands = await runtime.discoverCommands(webFront);
        assert(['echo', 'fail', 'linger', 'status', 'stream', 'wait'].every(name => cppCommands.has(name)) && cppCommands.get('echo') === 'Write its arguments',
            `The C++ commands must be discovered with their help: ${[...cppCommands.keys()]}`);
        const commandState = tag => webFront.cppFunction('test.command')(tag);
        const waitState = (tag, state) => eventually(async () => (await commandState(tag)) === state,
            async () => `Command ${tag} did not reach ${state}: ${await commandState(tag)}`);
        const lineContext = (signal = new AbortController().signal, chunks = []) => ({...context, cppCommands, signal, write: text => chunks.push(text)});
        const streamed = [];
        assert(await runtime.runLine('stream', lineContext(undefined, streamed)) === '', 'A C++ command resolves once it returns');
        assert(streamed.length >= 3 && streamed.join('') === 'é'.repeat(75000) + '\r\n', `Long C++ output must stream in pieces under the bridge limit: ${streamed.length}`);
        const crlf = [];
        await runtime.runLine('crlf', lineContext(undefined, crlf));
        assert(crlf.join('') === 'one\r\ntwo\r\n', `A CRLF split between two writes must stay one line break: ${JSON.stringify(crlf.join(''))}`);
        const thrown = await failure(runtime.runLine('fail', lineContext()));
        assert(thrown?.message === 'command failed on purpose' && thrown.exitCode === 1, `A C++ exception must reject the command: ${thrown}`);
        const exitCode = await failure(runtime.runLine('status 3', lineContext()));
        assert(exitCode?.exitCode === 3 && /exited with code 3/.test(exitCode.message), `A C++ exit code must be reported: ${exitCode}`);
        assert(/Unknown command: absent/.test((await failure(runtime.runLine('absent', lineContext())))?.message), 'An unknown command must be refused');
        // The project commands keep their prefix: a bare one is not run, the line to type is given.
        const bare = await failure(runtime.runLine('install react', lineContext()));
        assert(bare?.message === 'Unknown command: install. Did you mean: wf install react?', `A wf command typed without wf must name the line to type: ${bare?.message}`);
        // The file commands of the terminal read the project through the application's callbacks, Store::entries included.
        const names = await runtime.runLine('ls', lineContext());
        assert(/\bui\/( |\r\n|$)/.test(names) && names.includes('webfront.project.json') && !names.includes('.webfront'), `ls must list the project without its hidden entries: ${names}`);
        const long = await runtime.runLine('ls -la', lineContext());
        assert(/^- +\d+  \d{4}-\d\d-\d\d \d\d:\d\d  webfront\.project\.json  \[manifest\]\r?$/m.test(long) && /^d +-  \S+ \S+  \.webfront\/  \[managed by wf\]\r?$/m.test(long),
            `ls -l must give sizes, dates and natures: ${long}`);
        assert(/\[entry main\]/.test(await runtime.runLine('ls -l ui/main.tsx', lineContext())), 'ls -l must name an entry of the manifest');
        // ls -l recognizes a library without Store::entries by the bridge's own error for a callback that is not registered.
        const unregistered = await failure(webFront.cppFunction('webfront.developer.absent')());
        assert(String(unregistered?.message).includes("C++ function 'webfront.developer.absent' was not found"),
            `The bridge must name a callback that is not registered the way the environment reads it: ${unregistered?.message}`);
        assert((await runtime.runLine('cat webfront.project.json', lineContext())).includes('"entries"'), 'cat must print a project file');
        assert(/is not a text file|is larger than 1 MiB/.test((await failure(runtime.runLine('cat .webfront/developer/environment/esbuild.wasm', lineContext())))?.message), 'cat must refuse a binary file');
        assert(/^\.\r\n(.*\r\n)*[├└]── ui\/\r\n/.test(await runtime.runLine('tree -L 1', lineContext())), 'tree must draw the project');
        const served = await runtime.runLine('mounts', lineContext());
        assert(/\/webfront\/developer\/environment\/ +\.webfront\/developer\/environment\/ of the project \(published\)/.test(served) && served.includes('sha512-'),
            `mounts must describe the served layers and the environment: ${served}`);
        assert(/relative to the project directory/.test((await failure(runtime.runLine('cat ../outside', lineContext())))?.message), 'A file command must not leave the project');
        for (const name of ['rm', 'cd', 'edit'])
            assert(new RegExp(`^${name} is not provided: `).test((await failure(runtime.runLine(`${name} ui`, lineContext())))?.message), `${name} must be withheld with a reason`);
        const firstWords = (await runtime.complete('', {bridge: webFront, cppCommands})).candidates;
        assert(['ls', 'cat', 'tree', 'mounts', 'wf', 'echo'].every(name => firstWords.includes(name)) && !firstWords.includes('rm'), `Completion must offer the commands that exist: ${firstWords}`);
        assert((await runtime.complete('wf li', {bridge: webFront})).candidates.join() === 'list' && (await runtime.complete('wf list ', {bridge: webFront})).candidates.join() === '--tree',
            'Completion must offer wf list and its option');
        // An interruption: the terminal stops waiting at once, the next command answers while the first is still ending in C++.
        const interruptLinger = interruption();
        const lingering = failure(runtime.runLine('linger first', lineContext(interruptLinger.signal)));
        await waitState('first', 'running');
        interruptLinger.abort(new Error('Interrupted'));
        assert((await lingering)?.exitCode === 130, 'An interrupted C++ command must end with exit code 130');
        const echoed = [];
        await runtime.runLine('echo "after the interruption"', lineContext(undefined, echoed));
        assert(echoed.join('') === 'after the interruption\r\n', `The next command must run normally: ${echoed}`);
        assert(['running', 'stopping'].includes(await commandState('first')), 'The second command must answer before the first one ends');
        await waitState('first', 'stopping');
        await webFront.cppFunction('test.release')('first');
        await waitState('first', 'cancelled');
        // Sessions: a second browser has its own commands; a long command there does not delay this one, an interruption
        // here does not stop it, and its disconnection does.
        const sessionFrame = document.createElement('iframe');
        sessionFrame.src = '/fixtures/session.html';
        document.body.append(sessionFrame);
        // The session is a promise: its presence is checked, not its resolution.
        await eventually(() => Boolean(sessionFrame.contentWindow?.session), 'The second session did not load');
        const second = await sessionFrame.contentWindow.session;
        const secondWait = failure(second.runtime.runLine('wait second', {bridge: second.bridge, cppCommands: second.cppCommands, signal: new AbortController().signal}));
        await waitState('second', 'running');
        const interruptFirst = interruption();
        const firstWait = failure(runtime.runLine('wait here', lineContext(interruptFirst.signal)));
        await waitState('here', 'running');
        const echoStarted = performance.now();
        await runtime.runLine('echo isolated', lineContext());
        assert(performance.now() - echoStarted < 2000, 'A command in another session must not delay this one');
        interruptFirst.abort(new Error('Interrupted'));
        await firstWait;
        await waitState('here', 'cancelled');
        assert(await commandState('second') === 'running', 'An interruption in one browser must not stop the command of another');
        const browsers = await webFront.cppFunction('test.browsers')();
        // Its connection closes while its acknowledged command runs: the terminal stops waiting for an exit that cannot come.
        second.bridge.socket.close();
        const lost = await secondWait;
        assert(lost?.exitCode === 1 && /connection to the application closed/.test(lost.message),
            `A command of a closed connection must reject: ${lost?.message}`);
        await waitState('second', 'cancelled');
        await eventually(async () => await webFront.cppFunction('test.browsers')() === browsers - 1, 'The connection of a closed browser must be released');
        sessionFrame.remove();
        // The terminal itself, mounted in this page with a real xterm.js.
        const host = document.createElement('div');
        host.style.cssText = 'width:640px;height:240px';
        document.body.append(host);
        let exitedWith = null;
        let startupFiles;
        const terminalBridge = {socket: webFront.socket, cppFunction: name => name !== 'webfront.developer.read' ? webFront.cppFunction(name) :
            async (path, offset) => {
                if (!startupFiles || !['webfront.project.json', 'webfront-packages.lock.json'].includes(path))
                    return webFront.cppFunction(name)(path, offset);
                if (!startupFiles.has(path)) throw new Error('Cannot read project file: ' + path);
                return startupFiles.get(path).subarray(offset, offset + 256 * 1024);
            }};
        // The test sets the terminal's size itself: an observer following the element would race with it.
        const mounted = async () => runtime.mount({bridge: terminalBridge, config, terminal: host, preview: context.preview, onExit: code => { exitedWith = code; }, fitToElement: false});
        const {terminal, editor, stop} = await mounted();
        terminal.resize(80, 12);
        const buffer = () => terminal.buffer.active;
        const rendered = () => new Promise(resolve => terminal.write('', resolve));
        // Like xterm.js, one input per key; text may come as one input.
        const type = async (...inputs) => {
            for (const data of inputs) {
                terminal.input(data);
                await editor.whenIdle();
            }
            await rendered();
        };
        // A key pressed in the terminal, through xterm.js and its key handler (#721); xterm.js reads keyCode, which
        // KeyboardEvent's constructor does not set. The engine runs no default action for it: test.keys sends real keys.
        const press = init => {
            const event = new KeyboardEvent('keydown', {bubbles: true, cancelable: true, ...init});
            Object.defineProperty(event, 'keyCode', {get: () => ({Escape: 27, c: 67})[init.key] ?? 0});
            terminal.textarea.dispatchEvent(event);
            return event;
        };
        const rows = () => {
            const lines = [];
            for (let y = 0; y < buffer().length; ++y) lines.push(buffer().getLine(y).translateToString(true));
            return lines;
        };
        const cursorRow = () => buffer().baseY + buffer().cursorY;
        const lastRows = count => rows().slice(cursorRow() - count + 1, cursorRow() + 1);
        await type('echo hello\r');
        assert(JSON.stringify(lastRows(3)) === JSON.stringify(['> echo hello', 'hello', '> ']), `A C++ command must run from the terminal: ${lastRows(3)}`);
        // A click on the page around the terminal (its title, a notice, a blank area) keeps the input focus (#608).
        {
            const textarea = host.querySelector('.xterm-helper-textarea');
            const page = host.ownerDocument;
            const outside = page.body;
            assert(!host.contains(outside) && textarea.ownerDocument.activeElement === textarea, 'The terminal must have the focus before the click');
            // A press outside any focusable element moves the focus to the body, after the press event.
            const click = (target, {moveFocus = true} = {}) => {
                target.dispatchEvent(new MouseEvent('mousedown', {bubbles: true, cancelable: true, button: 0}));
                if (moveFocus) page.activeElement?.blur();
                for (const type of ['mouseup', 'click']) target.dispatchEvent(new MouseEvent(type, {bubbles: true, cancelable: true, button: 0}));
            };
            click(outside);
            await eventually(() => page.activeElement === textarea, 'A click on the page around the terminal must leave the terminal focused', {every: 10});
            await type('echo after-click\r');
            assert(lastRows(2)[0] === 'after-click', `Typing after a click outside the terminal must run: ${lastRows(3)}`);
            // An older selection of the terminal does not keep the focus away: a click that selects nothing gives it back.
            terminal.selectAll();
            assert(terminal.hasSelection(), 'The terminal must hold a selection');
            click(page.body);
            await eventually(() => page.activeElement === textarea, 'A click on the page must give the focus back although the terminal still holds an older selection', {every: 10});
            assert(terminal.hasSelection(), 'The click must leave the terminal\'s selection alone');
            await type('echo after-selection\r');
            assert(lastRows(2)[0] === 'after-selection', `Typing after a click that follows a selection must run: ${lastRows(3)}`);
            terminal.clearSelection();
            // A label hands the focus to its field, and the terminal leaves it there.
            const field = page.createElement('input'), label = page.createElement('label');
            field.id = 'webfront-608-field';
            label.htmlFor = field.id;
            label.textContent = 'Name';
            page.body.append(label, field);
            try {
                click(label);
                await delay(50);
                assert(page.activeElement === field, `A click on a label must leave the focus to its field: ${page.activeElement?.tagName}`);
                // Whatever takes the click, the terminal does not take the focus from a field of the page.
                field.focus();
                click(page.body, {moveFocus: false});
                await delay(50);
                assert(page.activeElement === field, 'A click that leaves a field focused must not move the focus to the terminal');
            } finally {
                label.remove();
                field.remove();
                terminal.focus();
            }
            // Two terminals in the page: a click gives the focus back to the one that had it, and to no other.
            const spare = page.createElement('div');
            spare.style.cssText = 'width:320px;height:120px';
            page.body.append(spare);
            const other = await runtime.mount({bridge: terminalBridge, config, terminal: spare, preview: context.preview, onExit: () => {}, fitToElement: false});
            try {
                const settle = () => delay(50);  // the focus is given back after the click, in a task of its own
                terminal.focus();
                click(host.querySelector('.xterm-screen'), {moveFocus: false});
                await settle();
                assert(page.activeElement === terminal.textarea, 'A click in a terminal must not give the focus to another terminal');
                other.terminal.focus();
                click(spare.querySelector('.xterm-screen'), {moveFocus: false});
                await settle();
                assert(page.activeElement === other.terminal.textarea, 'A click in the second terminal must keep it focused');
                click(page.body);
                await eventually(() => page.activeElement === other.terminal.textarea, 'A click on the page must give the focus back to the terminal that had it', {every: 10});
                // The workspace belongs to the first terminal, yet the second one answers to its state.
                const layoutState = () => page.documentElement.getAttribute('data-webfront-workspace');
                assert(layoutState() === 'terminal', `The page must lay the terminal out alone: ${layoutState()}`);
                try {
                    // The state changes after the click ends, before the focus is given back: the window now floats, and the
                    // terminal that owns it takes the keys, not the second one.
                    other.terminal.focus();
                    click(page.body);
                    context.preview.dispatchEvent(new Event('webfront-preview-navigating'));
                    assert(layoutState() === 'floating', `A shown interface must float the terminal: ${layoutState()}`);
                    await delay(100);
                    assert(page.activeElement !== other.terminal.textarea,
                        'The second terminal must not take the focus back once an interface has the window');
                    // With the interface already shown, a click on the page does not give the focus to any terminal.
                    other.terminal.focus();
                    assert(page.activeElement === other.terminal.textarea, 'The second terminal must hold the focus');
                    click(page.body);
                    await delay(100);
                    assert(page.activeElement !== other.terminal.textarea && page.activeElement !== terminal.textarea,
                        `No terminal must take the focus back while an interface is shown: ${page.activeElement?.className}`);
                } finally {
                    context.preview.hidden = false;
                    context.preview.hidden = true;
                    await eventually(() => layoutState() === 'terminal', 'The terminal must have the window again', {every: 10});
                }
            } finally {
                other.terminal.dispose();
                spare.remove();
                terminal.focus();
            }
        }
        // Initial dev errors must finish the session command, without an interruption (#560).
        for (const [manifest, message] of [[null, 'No webfront.project.json: run wf init'],
            [{format: 1, name: 'empty', version: '0.1.0'}, 'Usage: wf dev <entry.tsx>']]) {
            startupFiles = new Map(manifest ? [['webfront.project.json', new TextEncoder().encode(JSON.stringify(manifest))]] : []);
            try {
                terminal.input('wf dev\r');
                await delay(10);
                await eventually(() => !editor.busy, 'An invalid wf dev invocation must finish without an interruption', {every: 10});
                await editor.whenIdle();
                await rendered();
                assert(editor.status === 1 && rows().some(row => row.includes(message)) && lastRows(1)[0] === '> ',
                    `wf dev must report its error and restore the prompt: ${lastRows(4)}`);
                await type('echo recovered\r');
                assert(editor.status === 0 && lastRows(2)[0] === 'recovered', 'The next command must run after the startup error');
            } finally {
                startupFiles = undefined;
                if (editor.busy) await type('\x1b');
            }
        }
        // Cell widths: CJK, emoji, a flag, a ZWJ sequence and a combining mark.
        await type('漢字😀🇫🇷👨‍👩‍👧éx');
        assert(buffer().cursorX === 2 + 2 + 2 + 2 + 2 + 2 + 1 + 1, `Wide characters must take two cells: ${buffer().cursorX}`);
        // xterm.js draws each cluster where the editor placed it.
        const drawn = buffer().getLine(cursorRow());
        const cellsDrawn = [[2, '漢', 2], [4, '字', 2], [6, '😀', 2], [8, '🇫🇷', 2], [10, '👨‍👩‍👧', 2], [12, 'e\u0301', 1], [13, 'x', 1]]
            .map(([column, chars, width]) => [drawn.getCell(column).getChars() === chars, drawn.getCell(column).getWidth() === width]).flat();
        assert(cellsDrawn.every(Boolean), `xterm.js must draw the clusters with the editor's widths: ${cellsDrawn}`);
        await type('\x7f', '\x7f');
        assert(buffer().cursorX === 12 && editor.line === '漢字😀🇫🇷👨‍👩‍👧', `Backspace must erase whole clusters: ${buffer().cursorX} ${editor.line}`);
        await type('\x1b[D', '\x1b[D');
        assert(buffer().cursorX === 8, `The cursor must move over whole clusters: ${buffer().cursorX}`);
        // Ctrl+C is the system's copy (#721): with nothing selected, it neither sends \x03 nor clears the line.
        const copyKey = press({key: 'c', code: 'KeyC', ctrlKey: true});
        await rendered();
        assert(!copyKey.defaultPrevented && editor.line === '漢字😀🇫🇷👨‍👩‍👧' && buffer().cursorX === 8, `Ctrl+C must leave the line as it is: ${editor.line}`);
        await type('\x05', '\x15');
        assert(lastRows(1)[0] === '> ' && editor.line === '', 'Ctrl+U at the end must erase the line');
        // A line over several rows: wrapping, editing in the middle, a row filled exactly and a wide character at a row end.
        terminal.resize(20, 12);
        await rendered();
        assert(terminal.cols === 20, `The terminal must keep the width the test gives it: ${terminal.cols}`);
        await type('echo ' + 'a'.repeat(40));
        let top = cursorRow() - 2;
        assert(buffer().cursorX === 7 && JSON.stringify(rows().slice(top, top + 3)) === JSON.stringify(['> echo ' + 'a'.repeat(13), 'a'.repeat(20), 'a'.repeat(7)]),
            `A long line must wrap: ${rows().slice(top, top + 3)}`);
        await type('\x01', 'X');
        assert(cursorRow() === top && buffer().cursorX === 3 && JSON.stringify(rows().slice(top, top + 3)) === JSON.stringify(['> Xecho ' + 'a'.repeat(12), 'a'.repeat(20), 'a'.repeat(8)]),
            `Editing the start of a long line must redraw its rows: ${rows().slice(top, top + 3)}`);
        await type('\x05', 'b'.repeat(12));
        assert(cursorRow() === top + 3 && buffer().cursorX === 0, `A line filling its last row exactly must leave the cursor on the next row: ${cursorRow() - top} ${buffer().cursorX}`);
        await type('\x7f', '漢');
        assert(cursorRow() === top + 3 && buffer().cursorX === 2 && rows()[top + 2] === 'a'.repeat(8) + 'b'.repeat(11) && rows()[top + 3] === '漢',
            `A wide character must not split at a row end: ${buffer().cursorX} ${rows().slice(top + 2, top + 4)}`);
        await type('\x15');
        assert(cursorRow() === top && buffer().cursorX === 2 && rows()[top + 1] === '', 'Erasing a long line must clear its rows');
        terminal.resize(80, 12);
        await rendered();
        // Exit codes, errors and clear.
        await type('status 3\r');
        assert(editor.status === 3 && lastRows(2)[0] === 'Error: Command status exited with code 3', `An exit code must be shown: ${lastRows(2)}`);
        await type('fail\r');
        assert(editor.status === 1 && lastRows(2)[0] === 'Error: command failed on purpose', `A C++ exception must be shown as an error: ${lastRows(2)}`);
        await type('partial\r', 'x');
        assert(JSON.stringify(lastRows(2)) === JSON.stringify(['partial', '> x']), `Output without a final line break must not hold the prompt: ${lastRows(2)}`);
        await type('\x15');
        // Keys typed while a completion is pending are applied after it, Enter included.
        terminal.input('ec');
        terminal.input('\t');
        terminal.input('ho');
        terminal.input(' typed-ahead\r');
        for (let attempt = 0; editor.busy || lastRows(2)[0] !== 'ho typed-ahead'; ++attempt) {
            if (attempt === 200) throw new Error(`Keys typed during a completion must be kept: ${lastRows(3)}`);
            await editor.whenIdle();
            await rendered();
            await delay(10);
        }
        assert(lastRows(3)[0] === '> echo ho typed-ahead' && editor.ahead.length === 0, `The completed line must run once: ${lastRows(3)}`);
        await type('echo ok\r');
        assert(editor.status === 0, 'A successful command must reset the status');
        // Escape in the terminal (#721): the prompt comes back at once, and a command typed then runs while the first one
        // ends. The Stop button shows over the terminal's corner while the command runs: this terminal has no window bar.
        assert(stop.hidden && stop.parentNode === host, 'The Stop button must be hidden while no command runs');
        terminal.input('linger terminal\r');
        await waitState('terminal', 'running');
        const corner = stop.getBoundingClientRect(), area = host.getBoundingClientRect();
        assert(!stop.hidden && !stop.disabled && corner.width > 0 && corner.top - area.top < 40 && area.right - corner.right < 60,
            `The Stop button must show at the terminal's top right while a command runs: ${JSON.stringify(corner)}`);
        const escape = press({key: 'Escape', code: 'Escape'});
        await editor.whenIdle();
        await rendered();
        assert(escape.key === 'Escape' && editor.status === 130 && lastRows(2)[0] === 'Interrupted' && stop.hidden,
            `Escape must interrupt a C++ command with 130: ${lastRows(3)} ${editor.status}`);
        await type('echo next\r');
        const lingerState = await commandState('terminal');
        assert(editor.status === 0 && lastRows(2)[0] === 'next' && ['running', 'stopping'].includes(lingerState), `The next command must run while the first one ends: ${lastRows(3)} ${editor.status} ${lingerState}`);
        await waitState('terminal', 'stopping');
        await webFront.cppFunction('test.release')('terminal');
        // The Stop button interrupts a wf run script like Escape: its signal is aborted and it ends with 130.
        terminal.input('wf run coop\r');
        // The script starts in a worker that a loaded runner can hold back for seconds: the same limit as a page's start.
        await eventually(() => rows().some(row => row === 'waiting') && !stop.hidden,
            () => `The script did not start in ${bootstrapLimitMs / 1000} s: ${lastRows(3)}`,
            {attempts: bootstrapLimitMs / 20, every: 20});
        stop.click();
        assert(stop.disabled && host.ownerDocument.activeElement === terminal.textarea, 'The Stop button must disable itself and leave the keys in the terminal');
        await editor.whenIdle();
        await rendered();
        assert(editor.status === 130 && rows().some(row => /Script coop interrupted/.test(row)) && stop.hidden && lastRows(1)[0] === '> ',
            `The Stop button must interrupt wf run with 130: ${lastRows(4)} ${editor.status}`);
        // The system's copy and paste with real keys, where the frontend can send them (CEF): the engine copies the
        // terminal's selection on Ctrl+C, pastes it on Ctrl+V, Ctrl+A selects the terminal, Escape clears the selection and
        // interrupts a command.
        const native = async (...keys) => {
            const sent = await webFront.cppFunction('test.keys')(JSON.stringify(keys));
            assert(sent === 'sent' || sent === 'unsupported', `The keys could not be sent: ${sent}`);
            return sent === 'sent';
        };
        const ctrl = 2;
        terminal.focus();
        await type('echo clip-board\r');
        const copied = cursorRow() - 1;
        assert(rows()[copied] === 'clip-board', `The text to copy must be on screen: ${rows()[copied]}`);
        terminal.select(0, copied, 'clip-board'.length);
        if (await native(['c', 'KeyC', 67, ctrl])) {
            await progress('copy and paste with real keys');
            await delay(100);
            assert(editor.line === '' && terminal.getSelection() === 'clip-board', `Ctrl+C must copy without typing anything: ${JSON.stringify(editor.line)}`);
            await native(['Escape', 'Escape', 27, 0]);
            await eventually(() => !terminal.hasSelection(), 'Escape must clear the selection', {every: 20});
            await native(['v', 'KeyV', 86, ctrl]);
            await eventually(() => editor.line === 'clip-board', () => `Ctrl+V must paste the copied selection: ${JSON.stringify(editor.line)}`, {every: 20});
            await native(['a', 'KeyA', 65, ctrl]);
            await eventually(() => terminal.getSelection().includes('> echo clip-board'), 'Ctrl+A must select the terminal', {every: 20});
            assert(host.ownerDocument.getSelection()?.toString() === '', 'Ctrl+A must not select the page');
            await native(['Escape', 'Escape', 27, 0]);
            await eventually(() => !terminal.hasSelection(), 'Escape must clear the selection made by Ctrl+A', {every: 20});
            await type('\x15');
            terminal.input('linger keys\r');
            await waitState('keys', 'running');
            await native(['Escape', 'Escape', 27, 0]);
            await eventually(() => !editor.busy && editor.status === 130, () => `A real Escape must interrupt the command: ${editor.status}`, {every: 20});
            await waitState('keys', 'stopping');
            await webFront.cppFunction('test.release')('keys');
        } else terminal.clearSelection();
        // Pasted lines run one after the other; the last one, without a line break, waits on the prompt.
        // Keys typed one by one while a command runs are applied after it, Enter included.
        terminal.input('sleep 300\r');
        for (const key of [...'echo ahead', '\r']) terminal.input(key);
        await editor.whenIdle();
        await rendered();
        assert(JSON.stringify(lastRows(4)) === JSON.stringify(['> sleep 300', '> echo ahead', 'ahead', '> ']), `Keys typed during a command must be kept: ${lastRows(4)}`);
        terminal.paste('echo one\necho two\necho three');
        await editor.whenIdle();
        await rendered();
        assert(JSON.stringify(lastRows(5)) === JSON.stringify(['> echo one', 'one', '> echo two', 'two', '> echo three']), `A multi-line paste must run line by line: ${lastRows(5)}`);
        await type('\r');
        assert(lastRows(2)[0] === 'three', 'The pasted last line must run once submitted');
        // Completion of command names, wf subcommands, manifest scripts and project paths.
        const completed = async (text, expected) => {
            await type(text, '\t');
            assert(editor.line === expected, `${JSON.stringify(text)} must complete to ${JSON.stringify(expected)}: ${JSON.stringify(editor.line)}`);
            await type('\x15');
        };
        await completed('ec', 'echo ');
        await completed('wf ru', 'wf run ');
        await completed('wf run ge', 'wf run gen ');
        await completed('echo too', 'echo tools/');
        await completed('echo tools/js', 'echo tools/jsx.tsx ');
        await completed('hi', 'history ');
        await completed('echo /to', 'echo /to');  // project paths are relative: an absolute one is not completed
        // Paths with spaces and quotes: the completion reads the escaped or quoted word and extends it the same way.
        await writeFile("my dir/file one's.txt", 'x');
        await completed('echo my\\ d', 'echo my\\ dir/');
        await completed('echo my\\ dir/f', "echo my\\ dir/file\\ one\\'s.txt ");
        await completed('echo "my d', 'echo "my dir/');
        await completed('echo "my dir/f', `echo "my dir/file one's.txt" `);
        // A single quote cannot be written between single quotes: nothing is inserted.
        await completed("echo 'my dir/f", "echo 'my dir/f");
        await type('h', '\t');
        assert(editor.line === 'h' && lastRows(2)[0].includes('help') && lastRows(2)[0].includes('history'), `Several candidates must be listed: ${lastRows(2)}`);
        await type('\x15');
        await type('clear\r');
        assert(buffer().length === terminal.rows && rows()[0] === '> ', `clear must empty the screen and the scrollback: ${rows()[0]}`);
        // A line taller than the screen is drawn a screen at a time around the cursor, never duplicated on it.
        terminal.resize(20, 4);
        await rendered();
        const digits = '0123456789'.repeat(10).slice(0, 95);
        const tall = '> echo ' + digits;
        const layoutRow = index => tall.slice(20 * index, 20 * index + 20);
        const screen = () => rows().slice(buffer().baseY, buffer().baseY + terminal.rows);
        const shows = (first, cursorY, cursorX, message) => {
            const expected = [0, 1, 2, 3].map(index => layoutRow(first + index));
            assert(JSON.stringify(screen()) === JSON.stringify(expected) && buffer().cursorY === cursorY && buffer().cursorX === cursorX,
                `${message}: ${JSON.stringify(screen())} at ${buffer().cursorY},${buffer().cursorX}`);
        };
        await type('echo ' + digits);
        shows(2, 3, 2, 'The end of a tall line must be on screen');
        await type('\x01');
        shows(0, 0, 2, 'Home must show the start of a tall line, once');
        await type('\x05');
        shows(2, 3, 2, 'End must show the end of a tall line again');
        await type('\r');
        assert(lastRows(2)[0] === digits.slice(80) && lastRows(1)[0] === '> ', `A tall line must run: ${screen()}`);
        terminal.resize(80, 12);
        await type('clear\r');
        // Enter and Escape typed while a completion is pending: the command starts, then is interrupted at once.
        terminal.input('lin');
        terminal.input('\t');
        terminal.input('replay');
        terminal.input('\r');
        terminal.input('\x1b');
        await waitState('replay', 'stopping');
        await webFront.cppFunction('test.release')('replay');
        await eventually(() => !editor.busy, () => `Escape typed during a completion must interrupt the replayed command: ${lastRows(3)}`,
            {attempts: 100, every: 20});
        assert(editor.status === 130 && lastRows(3)[0] === '> linger replay', `The replayed command must be interrupted: ${lastRows(3)} ${editor.status}`);
        // The history is kept per project: a new terminal recalls it.
        await runtime.historySaved();
        const saved = JSON.parse(new TextDecoder().decode(await readFile(runtime.historyPath)));
        assert(saved.at(-1) === 'linger replay' && saved.includes('clear') && saved.includes('echo three'), `The history must be saved in the project: ${saved.slice(-3)}`);
        await type('exit 4\r');
        assert(exitedWith === 4 && editor.closed && lastRows(2)[0] === 'Session ended. Press Enter to start a new session.', `exit must end the session with its code: ${exitedWith}`);
        await type('echo ignored');
        assert(!editor.busy && editor.line === '', 'A closed session must ignore input');
        // The window stays open when the browser refuses to close it: Enter starts a new session.
        await type('\r');
        assert(!editor.closed && editor.status === 0 && lastRows(1)[0] === '> ', `Enter must start a new session after exit: ${lastRows(2)}`);
        await runtime.historySaved();
        terminal.dispose();
        host.replaceChildren();
        const again = await mounted();
        again.terminal.input('\x1b[A');
        await new Promise(resolve => again.terminal.write('', resolve));
        assert(again.editor.line === 'exit 4', `A new terminal must recall the project's history: ${again.editor.line}`);
        again.terminal.input('\x15');
        // Two terminals on the same project: each one adds its lines to the history, neither erases the other's.
        const otherHost = document.createElement('div');
        otherHost.style.cssText = 'width:640px;height:240px';
        document.body.append(otherHost);
        const other = await runtime.mount({bridge: webFront, config, terminal: otherHost, preview: context.preview, onExit: () => {}});
        for (const [session, line] of [[again, 'echo from-first'], [other, 'echo from-second'], [again, 'echo first-again']]) {
            session.terminal.input(line + '\r');
            await session.editor.whenIdle();
        }
        await runtime.historySaved();
        const shared = JSON.parse(new TextDecoder().decode(await readFile(runtime.historyPath)));
        assert(JSON.stringify(shared.slice(-3)) === JSON.stringify(['echo from-first', 'echo from-second', 'echo first-again']),
            `Terminals must not erase each other's history: ${shared.slice(-4)}`);
        other.terminal.dispose();
        otherHost.remove();
        // Two pages, each with its own runtime module, write their histories at the same time: no line is lost.
        const historyFrame = document.createElement('iframe');
        historyFrame.src = '/fixtures/session.html';
        document.body.append(historyFrame);
        await eventually(() => Boolean(historyFrame.contentWindow?.session), 'The second page did not load');
        const page = await historyFrame.contentWindow.session;
        const pageTerminal = await page.runtime.mount({bridge: page.bridge, config, terminal: historyFrame.contentDocument.getElementById('terminal'),
            preview: context.preview, onExit: () => {}, fitToElement: false});
        const lines = page => [1, 2, 3, 4, 5].map(index => `echo ${page}${index}`);
        again.terminal.paste(lines('here').join('\n') + '\n');
        pageTerminal.terminal.paste(lines('there').join('\n') + '\n');
        await Promise.all([again.editor.whenIdle(), pageTerminal.editor.whenIdle()]);
        await Promise.all([runtime.historySaved(), page.runtime.historySaved()]);
        const merged = JSON.parse(new TextDecoder().decode(await readFile(runtime.historyPath)));
        const missing = [...lines('here'), ...lines('there')].filter(line => !merged.includes(line));
        assert(missing.length === 0, `Concurrent pages must keep every history line: ${missing}`);
        // A history that cannot be read is never replaced by the lines of one terminal.
        await writeFile(runtime.historyPath, '{broken');
        again.terminal.input('echo kept\r');
        await again.editor.whenIdle();
        await runtime.historySaved();
        assert(new TextDecoder().decode(await readFile(runtime.historyPath)) === '{broken', 'A malformed history must be left unchanged');
        pageTerminal.terminal.dispose();
        historyFrame.remove();
        again.terminal.dispose();
        host.remove();
        // The application stops while this command runs: its shutdown must drain it (checked in C++).
        void failure(runtime.runLine('wait final', lineContext()));
        await waitState('final', 'running');
        await webFront.cppFunction('test.report')(true, 'WASM + npm + TSX + Life animation + deterministic headers + scripts + type check + terminal passed');
    }
} catch (error) {
    if (error instanceof Done)
        await webFront.cppFunction('test.report')(true, error.message);
    else {
        console.error(error);
        await webFront.cppFunction('test.report')(false, `${error.message ?? error}\n${error.stack ?? ''}`);
    }
} finally {
    if (lastPhase) await webFront.cppFunction('test.progress')(
        `${profileNow().toFixed(3)}ms end ${lastPhase.name} durationMs=${(profileNow() - lastPhase.time).toFixed(3)}`);
    setTimeout(() => globalThis.close(), 0);
}
