import { ParsedTag, CompiledTag } from './tags';

interface ScriptInfo {
    Title: string;
    ScriptType: 'V4.00' | 'V4.00+' | string;
    WrapStyle: '0' | '1' | '2' | '3';
    PlayResX: string;
    PlayResY: string;
    ScaledBorderAndShadow: 'yes' | 'no';
    Collisions: 'Normal' | 'Reverse';
    [name: string]: string;
}

interface ParsedASSStyles {
    format: string[];
    style: {
        Name: string;
        Fontname: string;
        Fontsize: string;
        PrimaryColour: string;
        SecondaryColour: string;
        OutlineColour: string;
        BackColour: string;
        Bold: string;
        Italic: string;
        Underline: string;
        StrikeOut: string;
        ScaleX: string;
        ScaleY: string;
        Spacing: string;
        Angle: string;
        BorderStyle: string;
        Outline: string;
        Shadow: string;
        Alignment: string;
        MarginL: string;
        MarginR: string;
        MarginV: string;
        Encoding: string;
    }[];
}

interface ParsedASSEventTextParsed {
    tags: { [K in keyof ParsedTag]: ParsedTag[K]; }[];
    text: string;
    drawing: string[][];
}

interface EffectBanner {
    name: 'banner';
    delay: number;
    leftToRight: number;
    fadeAwayWidth: number;
}

interface EffectScroll {
    name: 'scroll up' | 'scroll down';
    y1: number;
    y2: number;
    delay: number;
    fadeAwayHeight: number;
}

interface EffectUnknown {
    name: string;
}

interface ParsedASSEventText {
    raw: string;
    combined: string;
    parsed: ParsedASSEventTextParsed[];
}

interface ParsedASSEvent {
    Layer: number;
    Start: number;
    End: number;
    Style: string;
    Name: string;
    MarginL: number;
    MarginR: number;
    MarginV: number;
    Effect?: EffectBanner | EffectScroll | EffectUnknown;
    Text: ParsedASSEventText;
}

interface ParsedASSEvents {
    format: string[];
    comment: ParsedASSEvent[];
    dialogue: ParsedASSEvent[];
}

export interface ParsedASS {
    info: ScriptInfo;
    styles: ParsedASSStyles;
    events: ParsedASSEvents;
}

/**
 * Parse ASS string.
 * @param text
 */
export function parse(text: string): ParsedASS;

export function stringify(obj: ParsedASS): string;

export interface CompiledASSStyleTag {
    fn: string;
    fs: number;
    c1: string;
    a1: string;
    c2: string;
    a2: string;
    c3: string;
    a3: string;
    c4: string;
    a4: string;
    b: 0 | 1;
    i: 0 | 1;
    u: 0 | 1;
    s: 0 | 1;
    fscx: number;
    fscy: number;
    fsp: number;
    frz: number;
    xbord: number;
    ybord: number;
    xshad: number;
    yshad: number;
    fe: number;
    // TODO: [breaking change] delete `q`
    q: 0 | 1 | 2 | 3;
}

export interface CompiledASSStyle {
    style: {
        Name: string;
        Fontname: string;
        Fontsize: number;
        PrimaryColour: string;
        SecondaryColour: string;
        OutlineColour: string;
        BackColour: string;
        Bold: -1 | 0;
        Italic: -1 | 0;
        Underline: -1 | 0;
        StrikeOut: -1 | 0;
        ScaleX: number;
        ScaleY: number;
        Spacing: number;
        Angle: number;
        BorderStyle: 1 | 3;
        Outline: number;
        Shadow: number;
        Alignment: number;
        MarginL: number;
        MarginR: number;
        MarginV: number;
        Encoding: number;
    }
    tag: CompiledASSStyleTag;
}

export interface DialogueDrawingInstruction {
    type: 'M' | 'L' | 'C';
    points: {
        x: number;
        y: number;
    }[];
}

export interface DialogueDrawing {
    instructions: DialogueDrawingInstruction[];
    d: string;
    minX: number;
    minY: number;
    width: number;
    height: number;
}

export interface DialogueFragment {
    tag: CompiledTag;
    text: string;
    drawing?: DialogueDrawing;
    /**
     * Present only when the document was compiled with
     * `compile(text, { editableStyles: true })`. JSON-safe dependency source
     * used by `updateStyles` to re-project fs / PrimaryColour / alpha after
     * style patches and direct document edits.
     */
    origin?: FragmentStyleOrigin;
}

export interface DialogueSlice {
    style: string;
    fragments: DialogueFragment[];
}

export interface DialogueMarginOriginSide {
    /**
     * Raw event-line margin value: `0` means inherit from the style, any
     * non-zero value is an explicit override (even if equal to the style).
     */
    raw: number;
    /** Last projected margin value, used to detect direct caller edits. */
    last: number;
}

export interface DialogueMarginOrigin {
    left: DialogueMarginOriginSide;
    right: DialogueMarginOriginSide;
    vertical: DialogueMarginOriginSide;
}

export interface StyleFsOp {
    t: 'abs' | 'rel';
    /** Absolute font size (`abs`) or signed relative delta such as `2` for `\fs+2` (`rel`). */
    v?: number;
    d?: number;
}

export interface StyleColourOp {
    t: 'abs' | 'reset';
    /** Six-digit BBGGRR hex for `abs` operations. */
    v?: string;
}

export interface StyleAlphaOp {
    t: 'abs';
    /** Two-digit AA hex. */
    v: string;
}

export interface FragmentStyleOrigin {
    v: 1;
    fs: StyleFsOp[];
    c1: StyleColourOp[];
    a1: StyleAlphaOp[];
    last: {
        fs: number;
        c1: string;
        a1: string;
    };
}

export interface Dialogue {
    layer: number;
    start: number;
    end: number;
    style: string;
    name: string;
    margin: {
        left: number;
        right: number;
        vertical: number;
    }
    effect?: EffectBanner | EffectScroll | EffectUnknown;
    alignment: number;
    q: 0 | 1 | 2 | 3;
    slices: DialogueSlice[];
    /** Present only for documents compiled with `editableStyles: true`. */
    marginOrigin?: DialogueMarginOrigin;
    pos?: {
        x: number;
        y: number;
    };
    org?: {
        x: number;
        y: number;
    };
    move?: {
        x1: number;
        y1: number;
        x2: number;
        y2: number;
        t1: number;
        t2: number;
    };
    fade?: {
        type: 'fad';
        t1: number;
        t2: number;
    } | {
        type: 'fade';
        a1: number;
        a2: number;
        a3: number;
        t1: number;
        t2: number;
        t3: number;
        t4: number;
    };
    clip?: {
        inverse: boolean;
        scale: number;
        drawing?: DialogueDrawing;
        dots?: {
            x1: number;
            y1: number;
            x2: number;
            y2: number;
        }
    }
}

export interface CompiledASS {
    info: ScriptInfo;
    width: number;
    height: number;
    collisions: 'Normal' | 'Reverse';
    wrapStyle: 0 | 1 | 2 | 3;
    styles: { [styleName: string]: CompiledASSStyle };
    dialogues: Dialogue[];
    /**
     * Marker set to `true` when the document was compiled with
     * `compile(text, { editableStyles: true })` and therefore carries the
     * edit sources required by `updateStyles`.
     */
    editableStyles?: boolean;
}

export interface CompileOptions {
    /** Used for default values if they are not in `[Script Info]`. */
    defaultInfo?: Partial<ScriptInfo> | Record<string, string>;
    /** A `Default` style is generated from this when absent from the styles. */
    defaultStyle?: Record<string, string | number>;
    /**
     * Opt in to style editing sources on every fragment/dialogue and to the
     * `updateStyles` workflow. Defaults to `false`; when off the compiled
     * structure and decompiled output are unchanged. `\t` animation tags
     * are rejected while this is enabled.
     */
    editableStyles?: boolean;
}

/**
 * One style patch. Keys must be existing style names; only these fields are
 * editable. `Fontsize` is a positive finite number, margins are non-negative
 * integers and `PrimaryColour` is `&HAABBGGRR` or `&HAABBGGRR&`.
 */
export interface StyleUpdatePatch {
    Fontsize?: number;
    PrimaryColour?: string;
    MarginL?: number;
    MarginR?: number;
    MarginV?: number;
}

export type StyleChanges = {
    [styleName: string]: StyleUpdatePatch;
};

export function compile(text: string, options?: CompileOptions): CompiledASS;

export function decompile(obj: CompiledASS): string;

/**
 * Apply a style patch to an editable compiled document and return a fully
 * independent new document with every effective fs / PrimaryColour / alpha
 * and margin recomputed from the saved dependency sources. The input document
 * and `changes` are never mutated. Throws when the document has no editable
 * sources or the patch contains an unknown style/field or invalid value.
 */
export function updateStyles(document: CompiledASS, changes: StyleChanges): CompiledASS;
