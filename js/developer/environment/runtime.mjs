import {Terminal} from '@xterm/xterm';
import {FitAddon} from '@xterm/addon-fit';
import {LineEditor, tokenize, wordAtEnd, unicodeProvider, clearScreen, historyLimit, inline, attachShortcuts} from './terminal.mjs';
// The line editor and its interruption key, for a page that drives a command like the terminal (the integration specs).
export {LineEditor, interruptKey} from './terminal.mjs';
import {manifestPath, setManifestDirectory} from './manifest.mjs';
import {discoverCommands, runCommand, reservedNames} from './commands.mjs';
export {discoverCommands, reservedNames};
import {validateLock} from './packages.mjs';
import {call, readProject, publish, writeChunks} from './io.mjs';
import {isUnsafe} from './paths.mjs';
import {createStarter, starterNames} from './starter.mjs';
import {install, initProject} from './installer.mjs';
import {restore, describeRegistry} from './restore.mjs';
import {loadProject, syncNotice, resolveEntry, embedTarget, lockPath, packageRoot, noManifest} from './project.mjs';
import {parseRunOptions, scriptCommand, execTarget, scriptHost, runWorker, runResult, runDeadline, secondsLeft} from './scripts.mjs';
import {build, dev, showPreview, previewPage} from './development.mjs';
import {parseTestOptions, specFiles, jasmineCore, runnerFiles, runInFrame, reportResult, fitResult, stoppedRun, abortable, testDirectory} from './testing.mjs';
import {generateProvider, applicationPage} from './embed.mjs';
import {typescriptPackage, parseCheckOptions, checkHost} from './typecheck.mjs';
import {pinnedStarters} from './bootstrap.mjs';
import {createWorkspace, isManaged, layoutState, State} from './workspace.mjs';
import {prepareInspectors} from './inspector-host.mjs';
import {interfaceTarget} from './inspector-bridge.mjs';
import {connectAutomation as connectAgent, clipText, automationHelp, onAutomationNotice} from './automation.mjs';
import {writeBindings, checkBindings, hasBindings, bindingsPath} from './bindings.mjs';
import {ls, cat, tree, mounts, fileCommandHelp, withheld, withheldReason} from './files.mjs';
import {dependencyTree, why as whyInstalled, info as packageInfo} from './dependencies.mjs';

const encoder = new TextEncoder();
const decoder = new TextDecoder();
export {lockPath, packageRoot};
export async function readLock(bridge, optional = false) {
    try { return validateLock(JSON.parse(decoder.decode(await readProject(bridge, lockPath)))); }
    catch (error) {
        if (optional && error.message.includes('Cannot read project file:'))
            return {format: 1, roots: {}, packages: {}};
        throw error;
    }
}

const textFile = text => new Map([['output', encoder.encode(text)]]);
export {install};

async function readPackages(bridge, lock, signal) {
    const packages = {};
    for (const [id, node] of Object.entries(lock.packages)) {
        packages[id] = new Map();
        for (const path of node.files) {
            signal?.throwIfAborted();
            packages[id].set(path, await readProject(bridge, `${packageRoot}/${node.key}/${path}`));
        }
    }
    return packages;
}

// Serves the worker's project reads and settles the build with its result or error.
async function onWorkerMessage(bridge, worker, finish, data) {
    if (data.type === 'read') worker.postMessage(await answerRead(bridge, data));
    else if (data.type === 'result') finish(null, data.files);
    else if (data.type === 'error')
        finish(Object.assign(new Error(data.error), Array.isArray(data.diagnostics) ? {diagnostics: data.diagnostics} : {}));
}

function buildInWorker(bridge, message, signal) {
    return new Promise((resolve, reject) => {
        const worker = new Worker(new URL('./compiler.mjs', import.meta.url), {type: 'module'});
        const finish = (error, files) => {
            worker.terminate();
            clearTimeout(timeout);
            signal?.removeEventListener('abort', abort);
            error ? reject(error) : resolve(files);
        };
        const abort = () => finish(signal.reason ?? new Error('Interrupted'));
        const timeout = setTimeout(() => finish(new Error('Browser build timed out')), 120000);
        signal?.addEventListener('abort', abort, {once: true});
        worker.onerror = event => finish(new Error(event.message || 'Compiler worker failed'));
        worker.onmessage = ({data}) => onWorkerMessage(bridge, worker, finish, data);
        if (signal?.aborted) abort();
        else worker.postMessage(message);
    });
}

async function answerRead(bridge, {id, path}) {
    try { return {type: 'read-result', id, bytes: await readProject(bridge, path)}; }
    catch (error) { return {type: 'read-result', id, error: error.message}; }
}

const licenseFile = /(^|\/)(licen[cs]e|copying|notice)(\.|$)/i;

function dependencyNotices(lock, packages) {
    const notices = [`WebFront browser build; lock format ${lock.format}`];
    for (const [id, node] of Object.entries(lock.packages).sort(([a], [b]) => a < b ? -1 : a > b ? 1 : 0)) {
        notices.push(`${id} ${node.integrity}`);
        for (const [path, bytes] of packages[id])
            if (licenseFile.test(path)) notices.push(`${id}/${path}\n${decoder.decode(bytes)}`);
    }
    return notices.join('\n\n');
}

export async function compile(bridge, entry, signal) {
    // Without dependency there is no lock: wf init writes the manifest only, and wf dev and wf build already accept that.
    const lock = await readLock(bridge, true);
    const packages = await readPackages(bridge, lock, signal);
    const files = await buildInWorker(bridge, {type: 'build', entry, lock, packages}, signal);
    files.set('index.html', applicationPage(files));
    return {files, notices: dependencyNotices(lock, packages)};
}

async function create([starter, directory, ...extra], {bridge, config, signal}) {
    if (!starter || extra.length) throw new Error(`Usage: wf create <starter> [directory]${availableStarters(config)}`);
    return createStarter(bridge, config, [starter, directory ?? 'ui'], {signal});
}

const init = (args, {bridge, signal}) => initProject(bridge, args, {signal});

const registryOptions = (config, signal, write) =>
    ({registry: config.registry, registryExplicit: config.registryExplicit === true, signal, progress: text => write(text + '\r\n')});

async function installCommand(args, {bridge, config, signal, write = () => {}}) {
    const {lock, restored, registry} = await install(bridge, args, registryOptions(config, signal, write));
    const count = Object.keys(lock.packages).length;
    const summary = restored || !args.length ? `Installed ${count} packages (${restored} restored).` : `Installed ${count} packages.`;
    return `${summary} ${describeRegistry(registry)}. Lock: ${lockPath}`;
}

async function restoreCommand(args, {bridge, config, signal, write = () => {}}) {
    const result = await restore(bridge, args, registryOptions(config, signal, write));
    return result.registry ? `${result.text}\r\n${describeRegistry(result.registry)}` : result.text;
}

async function preview(args, {bridge, signal, preview: frame}) {
    if (args.length > 1) throw new Error('Usage: wf preview [entry.tsx|name]');
    const project = await loadProject(bridge);
    const entry = resolveEntry(project.manifest, args[0], 'wf preview <entry.tsx>');
    const result = await compile(bridge, entry, signal);
    result.files.set('index.html', previewPage(result.files));
    await publish(bridge, '.webfront/developer/preview', result.files, {signal});
    showPreview(frame);
    return syncNotice(project) + 'Preview ready.';
}

async function embed(args, {bridge, signal}) {
    const project = await loadProject(bridge);
    const {entry, output, className} = embedTarget(project.manifest, args);
    const result = await compile(bridge, entry, signal);
    await publish(bridge, output, textFile(generateProvider(result.files, className, result.notices)), {directory: false, signal});
    return `${syncNotice(project)}Generated ${output}. Use webfront::fs::${className} and recompile the application.`;
}

// wf bindings: the declarations of the application's C++ functions, written into the project.
async function bindings(args, {bridge, signal}) {
    if (args.length) throw new Error(`Usage: ${usage.bindings}`);
    const project = await loadProject(bridge);
    return syncNotice(project) + await writeBindings(bridge, project.manifest, signal);
}

// The compiler reads the package files it resolves, on demand, instead of the whole locked graph.
async function compileScript(bridge, lock, entry, signal) {
    const files = await buildInWorker(bridge, {type: 'script', entry, lock}, signal);
    return decoder.decode(files.get('script.js'));
}

const scriptWorker = () => new Worker(new URL('./script-worker.mjs', import.meta.url), {type: 'module'});

async function runModule({bridge, signal, write = () => {}, createWorker = scriptWorker}, project, {label, entry, args, deadline}) {
    const lock = project.lock ?? {format: 1, roots: {}, packages: {}};
    const permissions = project.manifest.permissions ?? {};
    const code = await compileScript(bridge, lock, entry, signal);
    const host = scriptHost({bridge, permissions, lock});
    const outcome = await runWorker({createWorker, host, signal, timeout: secondsLeft(deadline), write,
        message: {code, args, permissions, base: location.href}});
    // A script that ended by itself keeps the writes it did not await; a stopped one does not.
    await (outcome.reason === 'exit' ? host.finish() : host.stop());
    return runResult(label, outcome, host.publications);
}

async function loadManifest(bridge) {
    const project = await loadProject(bridge);
    if (!project.manifest) throw new Error(noManifest);
    return project;
}

// wf run [--timeout <seconds>] <script> [args...]
async function run(args, context) {
    const outcome = await exclusive(context, async owned => {
        const {timeout, target, args: extra} = parseRunOptions(args, 'wf run [--timeout <seconds>] <script> [args...]');
        const project = await loadManifest(owned.bridge);
        const depth = context.depth ?? 0;
        // The limit covers the scripts this one runs through wf commands, whatever their own --timeout.
        const deadline = runDeadline(timeout, context.deadline);
        const command = scriptCommand(project.manifest, target, extra, tokenize, depth);
        if (command.kind === 'wf') return {argv:command.argv, context:{...context, depth:depth + 1, deadline}};
        return {result:syncNotice(project) + await runModule(owned, project,
            {label: `Script ${target}`, entry: command.entry, args: command.args, deadline})};
    });
    // Hand the lease to the resolved command: a dev alias must release it while watching, just like wf dev.
    // Module scripts retain ownership through their complete execution and publication above.
    return outcome.argv ? execute(outcome.argv, outcome.context) : outcome.result;
}

// wf exec [--timeout <seconds>] <package>[:<entry>] [args...]
async function exec(args, context) {
    const {timeout, target, args: extra} = parseRunOptions(args, 'wf exec [--timeout <seconds>] <package>[:<entry>] [args...]');
    const project = await loadManifest(context.bridge);
    const {id, name, entry} = execTarget(project.lock, target);
    return syncNotice(project) + await runModule(context, project, {label: `${id}:${name}`, entry, args: extra, deadline: runDeadline(timeout, context.deadline)});
}

const checkWorker = () => new Worker(new URL('./typecheck-worker.mjs', import.meta.url), {type: 'module'});

// wf check [--timeout <seconds>]: a TypeScript type check with the locked typescript, in a Worker that writes nothing.
// snapshotBounds lowers the snapshot's bounds for the integration test.
async function check(args, {bridge, signal, write = () => {}, createWorker = checkWorker, deadline, snapshotBounds, onDiagnostics}) {
    const {timeout} = parseCheckOptions(args);
    const project = await loadManifest(bridge);
    const bindingsNotice = await checkBindings(bridge, project.manifest);
    // The declarations of the C++ functions belong to the program even where tsconfig.json or the entries miss them.
    const declarations = await hasBindings(bridge, project.manifest) ? [bindingsPath(project.manifest)] : [];
    const [typescript] = typescriptPackage(project.lock);
    const host = checkHost(bridge);
    const outcome = await runWorker({createWorker, host, signal, timeout: secondsLeft(runDeadline(timeout, deadline)), write,
        message: {lock: project.lock, typescript, entries: Object.values(project.manifest.entries ?? {}), declarations, bounds: snapshotBounds}});
    await host.stop();
    onDiagnostics?.(outcome.diagnostics ?? []);
    return syncNotice(project) + bindingsNotice + runResult('Type check', outcome, host.publications);
}

// Milliseconds before each new attempt to empty the directory of a finished run; the last attempt is not followed by a wait.
const cleanupRetryDelays = [20, 40, 80, 160, 320, undefined];

// wf test [--timeout <seconds>] [pattern]: the specs of "test.specs" under the Jasmine of the lock, in a frame of this page.
// context.onReport receives the structured report, also when the run fails. --timeout, never later than the deadline
// of the wf script that runs this command, covers the whole command: no step waits for the bridge past it, and an
// interruption ends every step as well.
async function test(args, {bridge, signal, write = () => {}, createFrame, onReport, deadline: inherited}) {
    const {timeout, pattern} = parseTestOptions(args);
    const deadline = runDeadline(timeout, inherited);
    const limit = new AbortController();
    // Forward an interruption into the deadline controller: older supported WebKit lacks AbortSignal.any.
    const interrupt = () => limit.abort(signal.reason);
    const preparing = limit.signal;
    const step = promise => abortable(promise, preparing);
    const runId = crypto.randomUUID();
    const directory = `${testDirectory}/${runId}`;
    let jasmineVersion = '';
    let reported = false;
    const finished = report => { reported = true; report.jasmine = jasmineVersion; onReport?.(report); return report; };
    let timer;
    try {
        timer = setTimeout(() => limit.abort(), secondsLeft(deadline) * 1000);
        signal?.addEventListener('abort', interrupt, {once: true});
        if (signal?.aborted) interrupt();
        const project = await step(loadManifest(bridge));
        const specs = specFiles(project.manifest);
        const lock = project.lock ?? {format: 1, roots: {}, packages: {}};
        const jasmine = jasmineCore(lock);
        jasmineVersion = jasmine.node.version;
        const files = await step(buildInWorker(bridge, {type: 'tests', specs, lock}, preparing));
        const jasmineBytes = await step(readProject(bridge, `${packageRoot}/${jasmine.node.key}/${jasmine.path}`));
        await step(publish(bridge, directory, runnerFiles(files, jasmineBytes), {signal: preparing}));
        clearTimeout(timer);
        signal?.removeEventListener('abort', interrupt);
        write(syncNotice(project));
        const report = finished(await runInFrame({pattern, timeout: Math.max(0.001, secondsLeft(deadline)), runId, signal, write, createFrame}));
        write('\n');
        return reportResult(report);
    } catch (error) {
        // An abort of the preparation ends the command like it ends a run: an interruption with 130, the limit with 124, and a report.
        if (!error.report) {
            if (signal?.aborted) error = stoppedRun('interrupted', pattern);
            else if (limit.signal.aborted) error = stoppedRun('timeout', pattern);
        }
        if (error.report && !reported) finished(error.report);
        throw error;
    } finally {
        clearTimeout(timer);
        signal?.removeEventListener('abort', interrupt);
        // The files of the run are not needed any more: an empty directory replaces them, for at most two seconds. The
        // server may still be sending a file to a frame removed in the middle of its run, and Windows refuses to replace
        // a directory with an open file: the publication is tried again once the server has had time to close it.
        let cleanupTimer, retryTimer, expired = false;
        const empty = async () => {
            for (const delay of cleanupRetryDelays) {
                try { return await publish(bridge, directory, new Map()); } catch { /* tried again below */ }
                if (expired || delay === undefined) return;
                await new Promise(resolve => { retryTimer = setTimeout(resolve, delay); });
            }
        };
        try {
            await Promise.race([empty(), new Promise(resolve => { cleanupTimer = setTimeout(resolve, 2000); })]);
        } finally {
            expired = true;
            clearTimeout(cleanupTimer);
            clearTimeout(retryTimer);
        }
    }
}

// wf list [--tree]: the locked packages, or their graph under the roots of the manifest.
async function list(args, {bridge}) {
    if (args.length > 1 || (args.length && args[0] !== '--tree')) throw new Error(`Usage: ${usage.list}`);
    const project = await loadProject(bridge);
    if (args.length) return syncNotice(project) + dependencyTree(project.lock);
    const names = Object.keys(project.lock?.packages ?? {}).sort().map(inline).join('\n');
    return syncNotice(project) + (names || 'No installed packages.');
}

// wf why <package> and wf info <package>: read from the lock, like wf list.
const lockQuery = (name, answer) => async (args, {bridge}) => {
    if (args.length !== 1 || args[0].startsWith('-')) throw new Error(`Usage: ${usage[name]}`);
    const project = await loadProject(bridge);
    return syncNotice(project) + answer(project.lock, args[0]);
};
const why = lockQuery('why', whyInstalled);
const info = lockQuery('info', packageInfo);

const availableStarters = config => starterNames(config).length ? ` (starters: ${starterNames(config).join(', ')})` : '';
const usage = {
    init: 'wf init [name]', create: 'wf create <starter> [directory]', install: 'wf install [--update] [<package>[@range] ...]',
    restore: 'wf restore [--offline]', run: 'wf run [--timeout <seconds>] <script> [args...]',
    exec: 'wf exec [--timeout <seconds>] <package>[:<entry>] [args...]', check: 'wf check [--timeout <seconds>]',
    test: 'wf test [--timeout <seconds>] [pattern]', bindings: 'wf bindings', list: 'wf list [--tree]', why: 'wf why <package>', info: 'wf info <package>', build: 'wf build [entry.tsx|name]', dev: 'wf dev [entry.tsx|name]',
    preview: 'wf preview [entry.tsx|name]', embed: 'wf embed <provider> | <entry.tsx> --output <Provider.hpp>',
    help: 'wf help [command|agents]'};
// What a command does, in one or two lines, for wf help <command>.
const purposes = {
    init: 'Writes webfront.project.json, the manifest every other command reads; it never replaces one.',
    create: config => 'Writes the sources of a starter into a new directory (ui by default); it never replaces one.\n' +
        `<starter> names a starter of this environment, not your project${availableStarters(config)}.\nThen: wf init, wf dev ui/<entry>.`,
    install: 'Resolves npm packages, verifies them and records exact versions in the lock; installation scripts are not run.',
    restore: 'Rebuilds the package cache from the lock; --offline only verifies it.',
    run: 'Runs a script of the manifest ("scripts") or a module of the project.',
    exec: 'Runs the command-line entry of an installed package.',
    check: 'Type-checks the entries with the locked typescript (wf install typescript) and tsconfig.json.',
    test: 'Runs the Jasmine specs of "test": {"specs": [...]} under the locked jasmine-core (wf install jasmine-core).',
    list: 'Lists the installed packages; --tree shows them under the dependencies of the manifest that bring them.',
    why: 'Shows which dependencies of the manifest bring a package, as chains of requirements.',
    info: 'Describes an installed package: license, integrity, files, dependencies and dependents.',
    build: 'Compiles the entries once into .webfront/developer/build/.',
    dev: 'Compiles a TypeScript/TSX entry (ui/main.tsx), shows the interface in the window and rebuilds on every save. Escape or the Stop button stops it.',
    preview: 'Compiles an entry once and shows the interface in the window.',
    embed: 'Compiles an entry and packages it as a C++ header for the distributed application.',
    bindings: 'Writes the TypeScript declarations of the C++ functions of this application (ui/webfront-bindings.d.ts, or "bindings" of the manifest); wf check refuses a stale copy.',
    help: 'Lists the commands, describes one, or with agents gives the sequence for an agent.'};
// The first thing an agent must learn: the model, the sequence, and that it can run the commands itself (docs/DEVELOPING_WITH_AGENTS.md).
const agentsHelp = config => `A WebFront application is C++ with a TypeScript/TSX interface in ui/, developed with wf dev.
New interface, in order:
  wf create app                 a starter${availableStarters(config)}, not the name of your project
  wf init                       the manifest webfront.project.json
  wf install <package>          only for the npm packages the interface imports
  wf dev ui/main.ts             rebuilds on every save; wf preview builds once
  wf check, wf test, wf embed <entry> --output generated/AppUI.hpp
  wf bindings            after changing what C++ registers: types webFront.cppFunction for wf check
An agent runs these itself, through MCP, once the application has called webfront::automation::enableAutomation:
the application prints its MCP URL (http://127.0.0.1:PORT/mcp) and the path of its private mcp.json, which holds the URL
and the Bearer token for the MCP client; never copy that file or its token into the project.
  webfront.session {}                                                        gives the session ID: S below
  webfront.start {session: S, operation: "create", arguments: {starter: "app"}}           returns a runId
  webfront.result {session: S, runId}                                        until the run ends; one run at a time
  webfront.start {session: S, operation: "preview", arguments: {entry: "ui/main.ts"}}    after each edit, in place of wf dev
  webfront.result {session: S, runId}                                        until the preview run ends
With the state grant, an agent also reads the running application, at once and without a run (reads only):
  webfront.state.functions {session: S}                                      what cppFunction registered, calls and errors
  webfront.state.watches {session: S}                                        the objects declared with app.watch
  webfront.state.children {session: S, watch, revision}                      a page of a watch's tree, from its root
Guide: docs/DEVELOPING_WITH_AGENTS.md`;
function help([topic, ...extra] = [], {config} = {}) {
    if (extra.length) throw new Error(`Usage: ${usage.help}`);
    if (topic === 'agents' || topic === '--agents') return agentsHelp(config);
    if (topic !== undefined) {
        if (!Object.hasOwn(usage, topic)) throw new Error(`Unknown help topic: ${topic}. Usage: ${usage.help}`);
        const purpose = purposes[topic];
        return `${usage[topic]}\n${typeof purpose === 'function' ? purpose(config) : purpose}`;
    }
    return Object.values(usage).join('\n') + '\nAgents: wf help agents (the sequence, and how to run wf through MCP).' +
        '\nEscape or the Stop button interrupts a command. No system shell is exposed.' + automationHelp();
}
const commands = {init, create, install: installCommand, restore: restoreCommand, run, exec, check, test, build, dev, preview, embed, bindings, list, why, info, help};

let executionToken = null, executionCount = 0, automationActive = false, cppActive = 0;
export async function exclusive(context, action, {settlesOnAbort = false} = {}) {
    const interruption = () => Object.assign(new Error(context.signal?.reason?.message ?? 'Interrupted'),{exitCode:130});
    if (context.signal?.aborted && !settlesOnAbort) throw interruption();
    const nested = executionToken !== null && context.executionToken === executionToken;
    if (context.executionToken && !nested) throw new Error('Developer operation no longer owns its lease');
    if (context.automation && cppActive) throw Object.assign(new Error('Developer environment is busy with an application command'),{code:'busy'});
    if (executionToken !== null && !nested) throw Object.assign(new Error('Developer environment is busy; wait or stop the active operation'),{code:'busy'});
    if (!nested) { executionToken = Symbol('developer operation'); automationActive = context.automation === true; }
    const token = executionToken;
    let abort, cancellationTimer;
    const interrupted = new Promise((_,reject) => {
        // Workers already have a two-second stop grace. Preserve their outcome and cleanup first,
        // then bound an unresponsive preparation/command Promise as well.
        abort = () => { cancellationTimer=setTimeout(() => reject(interruption()),2500); };
        if (!settlesOnAbort) context.signal?.addEventListener('abort',abort,{once:true});
    });
    ++executionCount;
    const release = () => {
        if (executionToken===token && --executionCount===0) {executionToken=null; automationActive=false;}
    };
    let running;
    try {
        try { running=Promise.resolve(action({...context,executionToken:token})).finally(release); }
        catch(error) {release(); throw error;}
        return await (settlesOnAbort ? running : Promise.race([running,interrupted]));
    }
    finally {
        clearTimeout(cancellationTimer);
        if (!settlesOnAbort) context.signal?.removeEventListener('abort',abort);
    }
}

export async function execute(args, context) {
    const [command = 'help', ...rest] = args;
    if (!Object.hasOwn(commands, command)) throw new Error(`Unknown wf command: ${command}`);
    if (command === 'run') return run(rest,context);
    // A watch keeps its compiler alive, but owns the shared window only while rebuilding/publishing.
    if (command === 'dev') return commands[command](rest,{...context,withBuild:action => exclusive(context,action)});
    // wf test already bounds cancellation and cleanup; retain its lease until that cleanup finishes.
    return exclusive(context, async owned => commands[command](rest, owned),{settlesOnAbort:command==='test'});
}

/** Automation operations this environment runs beyond the 0.6.3 set; the native owner refuses a grant it does not list. */
export const automationOperations = ['call', 'init', 'create', 'install', 'restore', 'embed', 'list', 'why', 'info', 'bindings'];
// The launcher's native configuration has no starters: they come from the environment's own manifest, as in the terminal.
export const connectAutomation = ({environment, ...context}) => connectAgent({...context, run:runNonInteractive, exclusive,
    config:{...context.config, starters:pinnedStarters(environment, new URL(context.config.environment, location.href))}});

/**
 * Runs one wf command without a terminal, for a page that the application drives: the command's output goes to
 * `write`, and the result {exitCode, output, report} is sent to C++ as JSON through `reporter` (for example
 * json => bridge.cppFunction('app.report')(json)) before `onExit(exitCode)` ends the session (by default, closes the
 * window). `report` is the structured report of wf test, null for other commands; the result is cut to fit a bridge string (see fitResult). A command that fails, or a result
 * that cannot be sent, ends with a non-zero code; it never stays open. Resolves with the result.
 */
export async function runNonInteractive(argv, {reporter, onExit = code => globalThis.close(code), write = () => {}, outputLimit = Infinity, ...context}) {
    if (outputLimit!==Infinity && (!Number.isSafeInteger(outputLimit) || outputLimit<0)) throw new Error('outputLimit must be a non-negative integer or Infinity');
    let exitCode = 0, output = '', report = null, truncated = false, diagnostics = [];
    const keepDiagnostics = values => {
        diagnostics = (values ?? []).slice(0,10).map(item => ({text:clipText(item.text ?? '',256),
            ...(item.location ? {file:clipText(String(item.location.file ?? '').replace(/^project:/,''),256),line:item.location.line,column:item.location.column+1} : {}),
            ...(!item.location && item.file ? {file:clipText(String(item.file).replace(/^project:/,''),256),line:item.line,column:item.column} : {}),
            ...(item.code === undefined ? {} : {code:item.code})}));
    };
    const append = text => {
        text = String(text ?? '');
        const combined = output + text;
        truncated ||= combined.length > outputLimit;
        output = Number.isFinite(outputLimit) ? clipText(combined,outputLimit,true) : combined;
    };
    const collect = text => { append(text); write(text); };
    try {
        setManifestDirectory(context.config?.manifestDirectory);
        // Not `output += await ...`: the left side is read before the command runs, which would drop what it wrote.
        const summary = await execute(argv, {...context, write: collect, onReport: value => { report = value; }, onDiagnostics:keepDiagnostics});
        append(summary);
    } catch (error) {
        exitCode = error?.exitCode ?? 1;
        if (error?.diagnostics) keepDiagnostics(error.diagnostics);
        append(error?.message ?? String(error));
    }
    const result = {exitCode, output, report, ...(truncated ? {truncated:true} : {}), ...(diagnostics.length ? {diagnostics} : {})};
    try { await reporter?.(JSON.stringify(fitResult(result))); }
    catch (error) {
        result.exitCode = exitCode || 1;
        result.output += `\nThe result could not be sent to the application: ${error?.message ?? error}`;
    }
    onExit(result.exitCode);
    return result;
}

// --- Terminal ----------------------------------------------------------------------------------------------------

export const historyPath = '.webfront/developer/history.json';
// Converts the "\n" line endings of a stream of output pieces to "\r\n", also when a "\r\n" is split between two pieces.
function terminalText() {
    let carriage = false;
    return text => {
        let converted = '';
        for (const char of String(text)) {
            if (char === '\n' && !carriage) converted += '\r';
            converted += char;
            carriage = char === '\r';
        }
        return converted;
    };
}

// The history's lines; none when the project has no history yet. A history that cannot be read or is not a JSON array
// of lines throws: it is shown as empty, but never replaced.
async function readHistory(bridge) {
    let bytes;
    try { bytes = await readProject(bridge, historyPath); }
    catch (error) {
        if (error?.message?.includes('Cannot read project file:')) return [];
        throw error;
    }
    let lines;
    try { lines = JSON.parse(decoder.decode(bytes)); } catch { lines = null; }
    if (!Array.isArray(lines)) throw new Error(`${historyPath} is not a JSON array of lines; it is left unchanged`);
    return lines.filter(line => typeof line === 'string' && !/[\r\n]/.test(line));
}

// The history is written after each command, one write at a time; a failed write keeps the terminal usable. Each change
// applies to the file as it is now, and is committed only if the file did not change since it was read: the terminals
// of other pages on the project, or of other applications, keep their lines.
let historyWrites = Promise.resolve();
// Another page writing the history, or having changed it since it was read: the change is tried again, shortly after.
const historyConflict = /changed since it was read|already being written/;
async function changeHistory(bridge, change) {
    for (let attempt = 1; ; ++attempt) {
        let id = null;
        try {
            const token = await call(bridge, 'state', historyPath);
            const lines = change(await readHistory(bridge)).slice(-historyLimit);
            id = await call(bridge, 'begin', historyPath, false);
            await writeChunks(bridge, {id, path: 'output', bytes: encoder.encode(JSON.stringify(lines))});
            await call(bridge, 'commitGroup', id, historyPath, token);
            return;
        } catch (error) {
            if (id !== null) await call(bridge, 'abort', id).catch(() => {});
            if (attempt === 20 || !historyConflict.test(error?.message)) throw error;
            await new Promise(resolve => setTimeout(resolve, 10 + Math.random() * 40));
        }
    }
}
function writeHistory(bridge, change) {
    historyWrites = historyWrites.then(() => changeHistory(bridge, change)).catch(() => {});
    return historyWrites;
}
const rememberLine = (bridge, line) => writeHistory(bridge, lines => lines.at(-1) === line ? lines : [...lines, line]);
/** Resolves once the history written so far is in the project. */
export const historySaved = () => historyWrites;

// Commands of the terminal itself; the application's C++ commands cannot take their names.
const builtins = {
    help: (_args, {cppCommands = new Map()}) => {
        const width = Math.max(7, ...[...cppCommands.keys()].map(name => name.length));
        const line = (name, text) => `${name.padEnd(width)}  ${text}`;
        return [line('wf', 'Project commands (manifest, packages, build): wf help lists them'),
            ...Object.entries(fileCommandHelp).map(([name, text]) => line(name, text)),
            line('clear', 'Clear the screen and its scrollback'),
            line('history', 'List the commands typed in this project; history -c clears them'),
            line('exit', 'End the session [with an exit code]'), line('help', 'List the commands'),
            ...[...cppCommands].map(([name, text]) => line(name, text)),
            'Paths are relative to the project. Escape or the Stop button interrupts a command. No system shell is exposed.'].join('\n');
    },
    ls: (args, {bridge, editor}) => ls(args, {bridge, width: editor?.columns?.() ?? 80, manifest: () => cachedManifest(bridge)}),
    cat: (args, {bridge, signal}) => cat(args, {bridge, signal}),
    tree: (args, {bridge, signal}) => tree(args, {bridge, signal}),
    mounts: (args, {bridge, config}) => mounts(args, {bridge, config}),
    // The file commands kept for the terminal without being provided: each says what to use instead.
    ...Object.fromEntries(withheld.map(name => [name, () => { throw new Error(withheldReason(name)); }])),
    clear: () => clearScreen,
    history: async (args, {editor, bridge}) => {
        if (args.length === 1 && args[0] === '-c') {
            editor.history.length = 0;
            editor.historyIndex = 0;
            await writeHistory(bridge, () => []);
            return '';
        }
        if (args.length) throw new Error('Usage: history [-c]');
        return editor.history.map((line, index) => `${String(index + 1).padStart(5)}  ${line}`).join('\n');
    },
    exit: (args, {editor, onExit = () => globalThis.close()}) => {
        if (args.length > 1 || (args.length && !/^\d{1,3}$/.test(args[0]))) throw new Error('Usage: exit [code]');
        const code = args.length ? Number(args[0]) : editor?.status ?? 0;
        editor?.close();
        onExit(code);
        // A window that a script did not open stays open: the terminal then waits for a new session.
        return 'Session ended. Press Enter to start a new session.';
    },
};

/** The commands the terminal handles before the application's: wf and the built-ins, which must be reservedNames. */
export const builtinNames = ['wf', ...Object.keys(builtins)];

/**
 * Runs a terminal line: a built-in command, a wf command or one of the application's C++ commands (context.cppCommands,
 * from discoverCommands). Resolves with the output for the terminal, "\r\n"-terminated lines; context.write receives
 * the output a command streams before that.
 */
export async function runLine(line, context) {
    const [command, ...args] = tokenize(line);
    if (command === undefined) return '';
    const toTerminalText = terminalText();  // one per command: its streamed pieces, then its result
    const write = text => context.write?.(toTerminalText(text));
    if (command === 'wf') return toTerminalText(await execute(args, {...context, write}));
    if (Object.hasOwn(builtins, command)) return toTerminalText(await builtins[command](args, context));
    if (context.cppCommands?.has(command)) {
        if (automationActive) throw new Error('Developer environment is busy with an automation operation');
        ++cppActive;
        try { return await runCommand(context.bridge, command, args, {signal: context.signal, write}); }
        finally {--cppActive;}
    }
    // The project commands keep their prefix, so that their names stay free for the application's (ADR-023).
    if (Object.hasOwn(commands, command)) throw new Error(`Unknown command: ${command}. Did you mean: wf ${[command, ...args].join(' ')}?`);
    throw new Error(`Unknown command: ${command}. Type help to list the commands.`);
}

// The entries of the project directory a partial path names, as completions of that path.
async function projectPaths(bridge, word) {
    if (word.startsWith('/')) return [];  // project paths are relative
    const directory = word.slice(0, word.lastIndexOf('/') + 1);
    if (directory && isUnsafe(directory.slice(0, -1))) return [];
    try {
        const names = JSON.parse(decoder.decode(await call(bridge, 'list', directory.slice(0, -1))));
        const hidden = !word.slice(directory.length).startsWith('.');
        return names.filter(name => !(hidden && name.startsWith('.'))).map(name => directory + name);
    } catch { return []; }
}

// The manifest as last read, kept while the project's state token for it does not change.
let manifestCache = {token: null, manifest: null};
async function cachedManifest(bridge) {
    const token = await call(bridge, 'state', manifestPath);
    if (token !== manifestCache.token) {
        let manifest = null;
        try { manifest = JSON.parse(decoder.decode(await readProject(bridge, manifestPath))); }
        catch { /* no manifest, or one that wf commands report */ }
        manifestCache = {token, manifest};
    }
    return manifestCache.manifest;
}

// The names that the manifest declares for the first argument of a wf command.
async function manifestNames(bridge, command) {
    const section = {run: 'scripts', build: 'entries', dev: 'entries', preview: 'entries', embed: 'providers'}[command];
    if (!section) return [];
    try { return Object.keys((await cachedManifest(bridge))?.[section] ?? {}); }
    catch { return []; }
}

// The names of the locked packages, for wf why and wf info.
async function lockedNames(bridge) {
    try { return Object.values((await readLock(bridge, true)).packages).map(node => node.name); }
    catch { return []; }
}

/**
 * Completes the word at the end of a line, escaped or quoted: command names first, then wf subcommands, the manifest's
 * scripts after wf run, its entries and providers after wf preview and wf embed, and project paths. Resolves with
 * {word, candidates}, the word's value and the full words that can replace it.
 */
export async function complete(line, {bridge, cppCommands = new Map()}) {
    const typed = wordAtEnd(line);
    const word = typed?.value ?? '';
    const matching = names => ({word, candidates: [...new Set(names)].filter(name => name.startsWith(word)).sort()});
    if (!typed) return matching([]);
    let before;
    try { before = tokenize(line.slice(0, typed.start)); }
    catch { return matching([]); }
    if (!before.length) return matching(['wf', ...Object.keys(builtins).filter(name => !withheld.includes(name)), ...cppCommands.keys()]);
    if (before[0] === 'wf' && before.length === 1) return matching(Object.keys(commands));
    if (before[0] === 'wf' && before.length === 2 && before[1] === 'run') return matching(await manifestNames(bridge, 'run'));
    if (before[0] === 'wf' && before.length === 2 && (before[1] === 'why' || before[1] === 'info')) return matching(await lockedNames(bridge));
    if (before[0] === 'wf' && before.length === 2 && before[1] === 'list') return matching(['--tree']);
    if (before[0] === 'wf' && before.length === 2) return matching((await Promise.all([manifestNames(bridge, before[1]), projectPaths(bridge, word)])).flat());
    return matching(await projectPaths(bridge, word));
}

// The Stop button: in the bar of the floating terminal window, else over the terminal's top right corner.
const stopStyles = `
.webfront-terminal-stop{box-sizing:border-box;height:24px;margin:0;padding:0 10px;display:inline-flex;align-items:center;gap:6px;border:1px solid #8a3d3d;border-radius:4px;background:#5a1f1f;color:#ffe3e3;font:12px system-ui;cursor:pointer}
.webfront-terminal-stop::before{content:'';width:8px;height:8px;background:currentColor}
.webfront-terminal-stop:hover:not(:disabled){background:#7a2626}
.webfront-terminal-stop:focus-visible{outline:2px solid #d7fa85;outline-offset:1px}
.webfront-terminal-stop:disabled{opacity:.55;cursor:default}
.webfront-terminal-stop[hidden]{display:none}
:not(.webfront-terminal-bar)>.webfront-terminal-stop{position:absolute;top:6px;right:18px;z-index:10}
.webfront-terminal-bar>.webfront-terminal-stop{margin:0 6px 0 auto}`;
const styledPages = new WeakSet();

/**
 * The Stop button of a terminal: shown while a command runs, it interrupts it like Escape (`interrupt`), then stays
 * disabled until the command has ended. Pressing it leaves the focus in the terminal.
 */
function stopButton(page, {interrupt, focus}) {
    if (!styledPages.has(page)) {
        styledPages.add(page);
        const style = page.createElement('style');
        style.textContent = stopStyles;
        page.head.append(style);
    }
    const button = page.createElement('button');
    button.type = 'button';
    button.className = 'webfront-terminal-stop';
    button.textContent = 'Stop';
    button.title = 'Stop the command (Esc)';
    button.setAttribute('aria-label', 'Stop the running command');
    button.setAttribute('aria-keyshortcuts', 'Escape');
    button.hidden = true;
    button.addEventListener('mousedown', event => event.preventDefault());  // the terminal keeps the focus
    button.addEventListener('click', () => {
        interrupt();
        focus();
    });
    return {
        button,
        /** A command starts: the button stops it until its signal is aborted. */
        running(signal) {
            Object.assign(button, {hidden: false, disabled: signal.aborted});
            signal.addEventListener('abort', () => { button.disabled = true; }, {once: true});
        },
        ended() {
            if (button.contains(page.activeElement)) focus();  // a hidden button would hold the keys
            Object.assign(button, {hidden: true, disabled: false});
        },
    };
}

/** The terminal of each page that had the focus last: the one a click on the page around the terminals gives it back to. */
const focusedTerminal = new WeakMap();

/**
 * Mounts the terminal in `element`. Each page has its own session: its history comes from the project, its C++
 * commands run in this browser's session. `onExit(code)` ends the session after exit (by default, closes the window).
 * `fitToElement: false` keeps the terminal's size as set by terminal.resize() instead of following the element's.
 * With a `preview` frame, the first terminal mounted lays the page out (workspace.mjs): the terminal alone while the
 * project has no interface, then the interface over the whole window and the terminal in a floating window that an icon
 * opens and collapses. `workspace: false` leaves the page as it is.
 */
export async function mount({bridge, config, terminal: element, preview, onExit, fitToElement = true, workspace: layout = true}) {
    setManifestDirectory(config?.manifestDirectory);
    const link = document.createElement('link');
    link.rel = 'stylesheet';
    link.href = new URL('./xterm.css', import.meta.url).href;
    await new Promise((resolve, reject) => {
        link.onload = resolve;
        link.onerror = () => reject(new Error('Cannot load terminal styles'));
        document.head.append(link);
    });
    const terminal = new Terminal({cursorBlink: true, allowProposedApi: true, theme: {background: '#141821'}});
    terminal.unicode.register(unicodeProvider);
    terminal.unicode.activeVersion = unicodeProvider.version;
    const fit = new FitAddon();
    terminal.loadAddon(fit);
    // The inspectors (#680) open from the tab's menu, in the container that reaches C++ (inspector-host.mjs).
    // The menu does not wait for the panel: a panel that cannot open is said in the terminal.
    let inspectors = null, editor = null;
    const openInspector = panel => inspectors.open(panel).catch(error => {
        const text = `\x1b[31mThe inspector could not open: ${error?.message ?? error}\x1b[0m`;
        if (editor) editor.notice(text); else terminal.write(`${text}\r\n`);
        workspace?.open({focus: false});  // a collapsed terminal would hide the diagnostic; the keys stay where they are
    });
    const workspace = layout && preview && !isManaged(preview) ? await createWorkspace({bridge, element, frame: preview, openInspector}) : null;
    if (workspace) inspectors = prepareInspectors({bridge, page: element.ownerDocument, access: workspace.inspectorAccess,
        inspected: () => interfaceTarget(preview),
        inspectorUrl: new URL('./inspector.html', import.meta.url).href});
    terminal.open(element);
    fit.fit();
    // Ctrl+C and ⌘C copy, Ctrl+V and ⌘V paste, Ctrl+A and ⌘A select all; Escape or the Stop button interrupts a command.
    attachShortcuts(terminal);
    const stop = stopButton(element.ownerDocument, {interrupt: () => editor?.interrupt(), focus: () => terminal.focus()});
    if (element.ownerDocument.defaultView.getComputedStyle(element).position === 'static') element.style.position = 'relative';
    element.append(stop.button);
    const write = text => terminal.write(text);
    // Keys typed while the commands and the history load are applied once the editor is ready.
    const early = [];
    const earlyInput = terminal.onData(data => early.push(data));
    const [cppCommands, history] = await Promise.all([
        discoverCommands(bridge).catch(error => {
            write(`\x1b[31mThe application's commands are unavailable: ${error?.message ?? error}\x1b[0m\r\n`);
            return new Map();
        }),
        readHistory(bridge).catch(() => [])]);
    earlyInput.dispose();
    const context = {bridge, config, preview, cppCommands, onExit};
    editor = new LineEditor({write, columns: () => terminal.cols, rows: () => terminal.rows, prompt: '> ', history,
        remember: line => rememberLine(bridge, line),
        run: async (line, signal) => {
            workspace?.command(true);  // the tab shows that a command runs, also while the terminal is collapsed
            stop.running(signal);
            try { return await runLine(line, {...context, editor, signal, write: text => editor.write(text)}); }
            finally {
                stop.ended();
                workspace?.command(false);
            }
        },
        complete: line => complete(line, context)});
    terminal.onResize(() => editor.resized());
    // An element without a size is not laid out: fitting to it would shrink the terminal and reflow its lines.
    const fitTerminal = () => { if (element.clientWidth && element.clientHeight) fit.fit(); };
    if (fitToElement) new ResizeObserver(fitTerminal).observe(element);
    terminal.onData(data => editor.handle(data));
    // While the terminal has the window, the page around it (title, notice, blank areas) is not part of it: a click there
    // would move the focus to the body and the keys would go nowhere (#608). Once the click ends, the terminal that had
    // the focus takes it back, unless the press started on a control, a label or in a terminal (xterm.js keeps its own focus and
    // selection, an older one included), the click selected text of the page, or an interface owns the window. A page
    // may hold several terminals: only the last one focused answers.
    const page = element.ownerDocument;
    terminal.textarea.addEventListener('focus', () => focusedTerminal.set(page, terminal));
    const ownsClick = target => !target.closest?.('.xterm,a,button,input,select,textarea,label,summary,iframe,[contenteditable],[tabindex]');
    // The workspace belongs to the first terminal mounted with the preview, but every terminal of the page answers to its state.
    const shownState = () => workspace ? workspace.state : preview && isManaged(preview) ? layoutState(preview) : State.terminal;
    let pressedOnPage = false;
    const press = event => {
        if (!element.isConnected) { page.removeEventListener('mousedown', press, true); page.removeEventListener('mouseup', release); return; }
        pressedOnPage = ownsClick(event.target);
        // The press comes before the browser moves the focus: whoever holds it now is the terminal to give it back to.
        if (page.activeElement === terminal.textarea) focusedTerminal.set(page, terminal);
    };
    // This terminal is the one to give the focus back to: it held it last, it is on the page, and it has the window.
    const answers = () => {
        const last = focusedTerminal.get(page);
        if (last && !last.element?.isConnected) focusedTerminal.delete(page);  // that terminal is gone: nobody answers this click
        return last === terminal && element.isConnected && shownState() === State.terminal;
    };
    const release = event => {
        const started = pressedOnPage;
        pressedOnPage = false;
        if (!started || !ownsClick(event.target) || !answers()) return;
        setTimeout(() => {
            // The click, or what it triggered, may have changed things since: an interface may own the window, another
            // terminal may hold the focus, and a field of the page may have it (a label gives it to its field).
            if (!answers()) return;
            const held = page.activeElement;
            if (held && held !== page.body && held !== page.documentElement && held !== terminal.textarea) return;
            if (!page.getSelection()?.toString()) terminal.focus();
        }, 0);
    };
    page.addEventListener('mousedown', press, true);
    page.addEventListener('mouseup', release);
    // Automation must be visible to the person using the terminal: say so once it is connected, grants and attach path included.
    onAutomationNotice(text => {
        write(`\r\x1b[K\x1b[33m${text}\x1b[0m\r\n`);
        if (!editor.busy) editor.showPrompt();
        workspace?.open({focus: false});  // a collapsed terminal would hide the notice
    });
    editor.showPrompt();
    for (const data of early) editor.handle(data);
    if (workspace) {
        // The interface the project already has fills the window; the keys go to it while the terminal is collapsed.
        if (workspace.interfaceExists) showPreview(preview);
        workspace.attach({focus: () => terminal.focus(), fit: fitToElement ? fitTerminal : undefined, stop: stop.button});
    } else terminal.focus();
    return {terminal, editor, workspace, stop: stop.button, inspectors: () => inspectors?.host() ?? null};
}
