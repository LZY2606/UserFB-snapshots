import { Properties as CSSProperties } from 'csstype';

export as namespace goober;

export interface DefaultTheme {}

export type Theme<T extends object> = keyof T extends never ? T : { theme: T };

export interface StyledFunction {
    // used when creating a styled component from a native HTML element
    <T extends keyof React.JSX.IntrinsicElements, P extends Object = {}>(
        tag: T,
        forwardRef?: ForwardRefFunction
    ): Tagged<
        React.JSX.LibraryManagedAttributes<T, React.JSX.IntrinsicElements[T]> &
            P &
            Theme<DefaultTheme>
    >;

    // used to extend other styled components. Inherits props from the extended component
    <PP extends Object = {}, P extends Object = {}>(
        tag: StyledVNode<PP>,
        forwardRef?: ForwardRefFunction
    ): Tagged<PP & P & Theme<DefaultTheme>>;

    // used when creating a component from a string (html native) but using a non HTML standard
    // component, such as when you want to style web components
    <P extends Object = {}>(tag: string): Tagged<P & Partial<React.JSX.ElementChildrenAttribute>>;

    // used to create a styled component from a JSX element (both functional and class-based)
    <T extends React.JSX.Element | React.JSX.ElementClass, P extends Object = {}>(
        tag: T,
        forwardRef?: ForwardRefFunction
    ): Tagged<P>;
}

// used when creating a styled component from a native HTML element with the babel-plugin-transform-goober parser
export type BabelPluginTransformGooberStyledFunction = {
    [T in keyof React.JSX.IntrinsicElements]: Tagged<
        React.JSX.LibraryManagedAttributes<T, React.JSX.IntrinsicElements[T]> & Theme<DefaultTheme>
    >;
};

export type ForwardRefFunction = {
    (props: any, ref: any): any;
};

export type ForwardPropsFunction = (props: object) => void;

export const styled: StyledFunction & BabelPluginTransformGooberStyledFunction;
export function setup<T>(
    val: T,
    prefixer?: (key: string, val: any) => string,
    theme?: Function,
    forwardProps?: ForwardPropsFunction
): void;
export function extractCss(target?: Element): string;
export function glob(
    tag: CSSAttribute | TemplateStringsArray | string,
    ...props: Array<string | number>
): void;
export function css(
    tag: CSSAttribute | TemplateStringsArray | string,
    ...props: Array<string | number>
): string;
export function keyframes(
    tag: CSSAttribute | TemplateStringsArray | string,
    ...props: Array<string | number>
): string;

/**
 * A transactional, reference-counted style scope bound to a Document or
 * ShadowRoot, created by {@link createStyleScope}.
 *
 * `css`, `keyframes` and `styled` use the same style writing API as the
 * global goober entries and go through the same compile chain (stable
 * class/animation identifiers, theme hook, prefixer and styled inheritance).
 * Rule generation must happen inside the owning scope's synchronous
 * `render(fn)`; `styled` components may be defined ahead of time.
 */
export interface StyleScope {
    css: typeof css;
    keyframes: typeof keyframes;
    styled: StyledFunction;
    /**
     * Runs `fn` synchronously, collects the rules generated during this
     * round and atomically replaces the scope's previous ownership set on
     * success. Returns `fn`'s return value. Throws the original error when
     * `fn` or a style function throws; a thenable return aborts the round
     * with a TypeError.
     */
    render<T>(fn: () => T): T;
    /**
     * Releases every rule owned by this scope. Shared rules stay alive for
     * the other scopes on the same target; the last owner removes the rule.
     * Idempotent. All other methods throw after disposal.
     */
    dispose(): void;
}

/**
 * Creates an isolated, round-based style scope for the given `target`
 * (the current `document` or a `ShadowRoot`). Scopes on the same target
 * share the physical rules of identical content (one stable rule per
 * class/animation name) with reference-counted ownership and stable
 * first-entry ordering; different shadow roots manage independent sheets.
 */
export function createStyleScope(target: Document | ShadowRoot): StyleScope;

export type StyledVNode<T> = ((props: T, ...args: any[]) => any) & {
    defaultProps?: T;
    displayName?: string;
};

export type StylesGenerator<P extends Object = {}> = (props: P) => CSSAttribute | string;

export type Tagged<P extends Object = {}> = <PP extends Object = { as?: any }>(
    tag:
        | CSSAttribute
        | (CSSAttribute | StylesGenerator<P & PP>)[]
        | TemplateStringsArray
        | string
        | StylesGenerator<P & PP>,
    ...props: Array<
        string | number | ((props: P & PP) => CSSAttribute | string | number | false | undefined)
    >
) => StyledVNode<Omit<P & PP, keyof Theme<DefaultTheme>>>;

export interface CSSAttribute extends CSSProperties {
    [key: string]: CSSAttribute | string | number | undefined | null;
}
