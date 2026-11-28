// The timeline of docs/images/life-watches.gif (docs/tools/LIFE_WATCHES_CAPTURE.md): copied into the ui/ of a capture project only.
const sleep = (ms: number) => new Promise(resolve => setTimeout(resolve, ms));
const here = (selector: string) => document.querySelector(selector) as HTMLElement;
const top = window.parent as Window & typeof globalThis;

async function until<T>(probe: () => T | null | undefined, what: string, ms = 20000): Promise<T> {
    const end = performance.now() + ms;
    for (;;) {
        const value = probe();
        if (value) return value;
        if (performance.now() > end) throw new Error('capture: timed out waiting for ' + what);
        await sleep(50);
    }
}

function menuItem(label: string) {
    return [...top.document.querySelectorAll('.webfront-menu-item')]
        .find(item => item.textContent?.trim().startsWith(label)) as HTMLElement | undefined;
}

const panel = () => (top.document.querySelector('.webfront-inspector-frame') as HTMLIFrameElement | null)?.contentDocument;

async function run() {
    await (window as any).webFront.ready;
    await until(() => here('[data-testid=play]'), 'play');
    await sleep(1000);
    here('[data-testid=view]').click();
    const tab = await until(() => top.document.querySelector('.webfront-terminal-toggle') as HTMLElement, 'tab');
    const box = tab.getBoundingClientRect();
    tab.dispatchEvent(new top.MouseEvent('contextmenu', {bubbles: true, cancelable: true, button: 2,
        clientX: box.left + box.width / 2, clientY: box.top + box.height / 2}));
    (await until(() => menuItem('C++ state'), 'menu'))!.click();
    (await until(() => menuItem('Watches'), 'watches entry'))!.click();
    for (const name of ['grid', 'generations'])
        (await until(() => panel()?.querySelector(`button[aria-label="Show the content of ${name}"]`) as HTMLElement, 'unfold ' + name)).click();
    await sleep(2500);
    here('[data-testid=step]').click();   // generation 1: C++ has computed a grid, both views agree
    await sleep(2500);
    document.title = 'capture-start';
    here('[data-testid=play]').click();
    await sleep(7500);
    here('[data-testid=play]').click();
    await sleep(1500);
    here('[data-testid=step]').click();
    await sleep(700);
    here('[data-testid=step]').click();
}

function report(error: unknown) {
    const lines = [String(error)];
    for (const frame of top.document.querySelectorAll('iframe')) {
        try {
            const inner = frame.contentDocument!;
            const labels = [...inner.querySelectorAll('button')].map(b => b.getAttribute('aria-label') ?? b.textContent);
            lines.push(`${frame.className} ${inner.location.href} buttons=${labels.join(' | ')} iframes=${inner.querySelectorAll('iframe').length}`);
        } catch (e) {
            lines.push(`${frame.className} no access: ${e}`);
        }
    }
    const out = document.createElement('pre');
    out.style.cssText = 'position:fixed;left:380px;top:40px;z-index:99999;background:#fff;color:#000;font:12px monospace;white-space:pre-wrap;width:780px';
    out.textContent = lines.join(String.fromCharCode(10));
    document.body.append(out);
}

run().catch(report);
