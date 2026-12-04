// The TypeScript declarations of the application's C++ functions (wf bindings): C++ writes the text from its registry,
// wf puts it in the project and wf check refuses a copy that no longer matches the running application.
import {publish, readProject} from './io.mjs';
import {defaultBindingsPath} from './manifest.mjs';

const encoder = new TextEncoder(), decoder = new TextDecoder();
// The answers of an application that cannot be asked: the page is not admitted, or its library predates the function.
const unreachable = ['webfront.inspector.denied', 'webfront.notFound'];
const declarations = bridge => bridge.cppFunction('webfront.inspector.bindings')();
export const bindingsPath = manifest => manifest?.bindings ?? defaultBindingsPath;

async function written(bridge, path) {
    try { return decoder.decode(await readProject(bridge, path)); }
    catch (error) {
        if (error.message.includes('Cannot read project file:')) return null;
        throw error;
    }
}

export const hasBindings = async (bridge, manifest) => await written(bridge, bindingsPath(manifest)) !== null;

/** Writes the declarations; a file that already has this text is left untouched. */
export async function writeBindings(bridge, manifest, signal) {
    const path = bindingsPath(manifest), text = await declarations(bridge);
    if (await written(bridge, path) === text) return `${path} is up to date.`;
    await publish(bridge, path, new Map([['output', encoder.encode(text)]]), {directory: false, signal});
    return `Generated ${path}.`;
}

/**
 * Throws when the project's declarations differ from the application's. Returns a line for the output of wf check:
 * empty, or why they could not be compared. A project without the file is not checked, unless the manifest names it.
 */
export async function checkBindings(bridge, manifest) {
    const path = bindingsPath(manifest), text = await written(bridge, path);
    if (text === null) {
        if (manifest?.bindings !== undefined) throw new Error(`${path} is missing: run wf bindings.`);
        return '';
    }
    let current;
    try { current = await declarations(bridge); }
    catch (error) {
        // Any other failure says that the application cannot write its declarations (two structures of one name).
        if (!unreachable.includes(error?.code)) throw new Error(`The application cannot write its declarations: ${error.message}`);
        return `Warning: ${path} was not compared with the application: ${error.message}\r\n`;
    }
    if (current !== text) throw new Error(`${path} is stale: the C++ functions of the application changed. Run wf bindings, then wf check.`);
    return '';
}
