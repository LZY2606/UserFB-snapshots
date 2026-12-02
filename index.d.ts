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

export declare type GlyphEditOptions = {
    /** Distance radius in pixels used by the SDF byte mapping; must be a finite positive number. */
    radius?: number;
    /** Fraction of the radius used for the inside edge gradient; must be in [0, 1]. */
    cutoff?: number;
};

/** A single row-strided alpha patch. Rows are `stride` bytes apart; only the
 *  first `width` bytes of each row are applied. Later overlapping patches win. */
export declare type GlyphPatch = {
    x: number;
    y: number;
    width: number;
    height: number;
    stride: number;
    data: ArrayLike<number>;
};

/** Compact SDF bytes for the rectangle that changed during an update.
 *  `data` is row-major with `width` columns and `height` rows. An update with
 *  no byte changes returns width/height 0 and an empty `data`. */
export declare type GlyphEditUpdateResult = {
    x: number;
    y: number;
    width: number;
    height: number;
    data: Uint8ClampedArray;
    /** Number of unique input window pixels used for the distance computation. */
    workPixels: number;
};

export declare type GlyphEditSession = {
    readonly width: number;
    readonly height: number;
    readonly radius: number;
    readonly cutoff: number;
    /** Copy of the current full compact width x height encoded SDF grid. */
    snapshot(): Uint8ClampedArray;
    /** Apply a batch of in-image patches and return the changed SDF rectangle. */
    update(patches: GlyphPatch[]): GlyphEditUpdateResult;
};

/** Encode a Canvas-independent raw alpha grid into compact TinySDF-style SDF bytes. */
export declare function encodeAlpha(
    alpha: ArrayLike<number>,
    width: number,
    height: number,
    stride: number,
    options?: GlyphEditOptions
): Uint8ClampedArray;

/** Create a reusable incremental edit session for a fixed-size alpha texture.
 *  Out-of-image cells are treated as transparent and participate in the
 *  distance definition; invalid layout/options/patches throw without changing
 *  the previous session state. */
export declare function createGlyphEditSession(
    alpha: ArrayLike<number>,
    width: number,
    height: number,
    stride: number,
    options?: GlyphEditOptions
): GlyphEditSession;
