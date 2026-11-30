export declare type TinySDFOptions = {
    fontSize?: number;
    buffer?: number;
    radius?: number;
    cutoff?: number;
    fontFamily?: string;
    fontWeight?: string;
    fontStyle?: string;
    lang?: string;
};

export declare type GlyphEditOptions = {
    radius: number;
    cutoff: number;
};

export declare type GlyphPatch = {
    x: number;
    y: number;
    width: number;
    height: number;
    data: Uint8Array | Uint8ClampedArray;
    stride: number;
};

export declare type GlyphEditResult = {
    x: number;
    y: number;
    width: number;
    height: number;
    data: Uint8ClampedArray;
    workPixels: number;
};

export declare type GlyphEditSession = {
    snapshot(): Uint8ClampedArray;
    update(patches: GlyphPatch[]): GlyphEditResult;
};

export default class TinySDF {
    constructor(options: TinySDFOptions);
    draw(char: string): {
        data: Uint8ClampedArray;
        width: number;
        height: number;
        glyphWidth: number;
        glyphHeight: number;
        glyphTop: number;
        glyphLeft: number;
        glyphAdvance: number;
    };
}

// Canvas-free raw-alpha entry of the same distance encoding used by TinySDF.draw
export declare function encodeAlphaSDF(
    alpha: Uint8Array | Uint8ClampedArray,
    width: number,
    height: number,
    stride: number,
    radius: number,
    cutoff: number
): Uint8ClampedArray;

// reusable incremental editing session for a fixed-size alpha texture
export declare function createGlyphEditSession(
    alpha: Uint8Array | Uint8ClampedArray,
    width: number,
    height: number,
    stride: number,
    options: GlyphEditOptions
): GlyphEditSession;
