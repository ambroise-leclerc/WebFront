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
    const unique: WebFrontInput<string[]> = new Set(['a']);
    const entries: WebFrontInput<[string, number][]> = new Map([['a', 1]]);
    // @ts-expect-error the brand of a list is not a property of the wrapper
    void webFront.list(['a']).webFrontItems;
    const either: WebFrontCall<(a: string) => Promise<void>> & WebFrontCall<(a: number) => Promise<void>> = async () => {};
    void either('a');
    void either(1);
    const numbers: WebFrontInput<Int32Array>[] = [new Int32Array(1), webFront.list([1, 2]), [1, 2]];
    // @ts-expect-error a list of strings is not a list of numbers
    const texts: WebFrontInput<Int32Array> = webFront.list(['a']);
    void numbers;
    void texts;
    void names;
    void unique;
    void entries;
}
