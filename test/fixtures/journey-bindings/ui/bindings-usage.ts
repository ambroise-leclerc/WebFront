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
}
