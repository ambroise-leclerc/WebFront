// What wf check verifies against the declarations that wf bindings wrote from the driver's C++ functions (#755).
export async function use(): Promise<void> {
    await webFront.cppFunction('wf.progress')('started');
    // @ts-expect-error no C++ function has this name
    webFront.cppFunction('wf.progres');
    // @ts-expect-error the function takes a string
    await webFront.cppFunction('wf.progress')(1);
    // @ts-expect-error the function returns nothing
    const answer: string = await webFront.cppFunction('wf.progress')('done');
    void answer;
    // webFront.list() is not an array, and is what a list argument takes.
    const names: WebFrontInput<string[]> = webFront.list(['a']);
    // @ts-expect-error the wrapper has no array operations
    void webFront.list(['a']).length;
    void names;
}
