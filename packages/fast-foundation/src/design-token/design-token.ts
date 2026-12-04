import {
    Behavior,
    Binding,
    BindingObserver,
    CSSDirective,
    defaultExecutionContext,
    FASTElement,
    observable,
    Observable,
    Subscriber,
} from "@microsoft/fast-element";
import { composedParent } from "../utilities/composed-parent.js";
import { composedContains } from "../utilities/composed-contains.js";
import {
    PropertyTargetManager,
    RootStyleSheetTarget,
} from "./custom-property-manager.js";
import type {
    DerivedDesignTokenValue,
    DesignTokenConfiguration,
    DesignTokenValue,
    StaticDesignTokenValue,
} from "./interfaces.js";
import { defaultElement } from "./custom-property-manager.js";
/* eslint-disable @typescript-eslint/no-non-null-assertion */
/**
 * Describes a DesignToken instance.
 * @public
 */
export interface DesignToken<
    T extends string | number | boolean | BigInteger | null | Array<any> | symbol | {}
> {
    /**
     * The name of the token
     */
    readonly name: string;

    /**
     * A list of elements for which the DesignToken has a value set
     */
    readonly appliedTo: HTMLElement[];

    /**
     * Get the token value for an element.
     * @param element - The element to get the value for
     * @returns - The value set for the element, or the value set for the nearest element ancestor.
     */
    getValueFor(element: HTMLElement): StaticDesignTokenValue<T>;

    /**
     * Sets the token to a value for an element.
     * @param element - The element to set the value for.
     * @param value - The value.
     */
    setValueFor(element: HTMLElement, value: DesignTokenValue<T> | DesignToken<T>): void;

    /**
     * Removes a value set for an element.
     * @param element - The element to remove the value from
     */
    deleteValueFor(element: HTMLElement): this;

    /**
     * Associates a default value to the token
     */
    withDefault(value: DesignTokenValue<T> | DesignToken<T>): this;

    /**
     * Subscribes a subscriber to change records for a token. If an element is provided, only
     * change records for that element will be emitted.
     */
    subscribe(subscriber: DesignTokenSubscriber<this>, target?: HTMLElement): void;

    /**
     * Unsubscribes a subscriber from change records for a token.
     */
    unsubscribe(subscriber: DesignTokenSubscriber<this>, target?: HTMLElement): void;

    /**
     * Sets the element that a target element's theme is inherited from. The target and any
     * descendants that inherit their theme through the target will resolve design token values
     * from the provided provider rather than from the target's composed DOM parent.
     *
     * Passing `null` removes an explicit theme parent and restores the standard composed DOM
     * inheritance for the target.
     *
     * @param target - The element whose theme inheritance source should be changed.
     * @param provider - The element to inherit the theme from, or `null` to restore composed DOM
     * inheritance. Both elements must belong to the same document.
     */
    setThemeParent(target: HTMLElement, provider: HTMLElement | null): void;
}

/**
 * A {@link (DesignToken:interface)} that emits a CSS custom property.
 * @public
 */
export interface CSSDesignToken<
    T extends
        | string
        | number
        | boolean
        | BigInteger
        | null
        | Array<any>
        | symbol
        | ({
              createCSS?(): string;
          } & Record<PropertyKey, any>)
> extends DesignToken<T>, CSSDirective {
    /**
     * The {@link (DesignToken:interface)} formatted as a CSS custom property if the token is
     * configured to write a CSS custom property.
     */
    readonly cssCustomProperty: string;
}

/**
 * Change record provided to to a {@link DesignTokenSubscriber} when a token changes for a target.
 * @public
 */
export interface DesignTokenChangeRecord<T extends DesignToken<any>> {
    /**
     * The element for which the value was changed
     */
    target: HTMLElement;

    /**
     * The token that was changed
     */
    token: T;
}

/**
 * A subscriber that should receive {@link DesignTokenChangeRecord | change records} when a token changes for a target
 * @public
 */
export interface DesignTokenSubscriber<T extends DesignToken<any>> {
    handleChange(record: DesignTokenChangeRecord<T>): void;
}

/**
 * Implementation of {@link (DesignToken:interface)}
 */
class DesignTokenImpl<T extends { createCSS?(): string }> extends CSSDirective
    implements DesignToken<T> {
    public readonly name: string;
    public readonly cssCustomProperty: string | undefined;
    public readonly id: string;
    private cssVar: string | undefined;
    private subscribers = new WeakMap<
        HTMLElement | this,
        Set<DesignTokenSubscriber<this>>
    >();
    private _appliedTo = new Set<HTMLElement>();
    public get appliedTo() {
        return [...this._appliedTo];
    }

    public static from<T extends { createCSS?(): string }>(
        nameOrConfig: string | DesignTokenConfiguration
    ): DesignTokenImpl<T> {
        return new DesignTokenImpl<T>({
            name: typeof nameOrConfig === "string" ? nameOrConfig : nameOrConfig.name,
            cssCustomPropertyName:
                typeof nameOrConfig === "string"
                    ? nameOrConfig
                    : nameOrConfig.cssCustomPropertyName === void 0
                    ? nameOrConfig.name
                    : nameOrConfig.cssCustomPropertyName,
        });
    }

    public static isCSSDesignToken<
        T extends
            | string
            | number
            | boolean
            | symbol
            | any[]
            | Uint8Array
            | ({ createCSS?(): string } & Record<PropertyKey, any>)
            | null
    >(token: DesignToken<T> | CSSDesignToken<T>): token is CSSDesignToken<T> {
        return typeof (token as CSSDesignToken<T>).cssCustomProperty === "string";
    }

    public static isDerivedDesignTokenValue<T>(
        value: any
    ): value is DerivedDesignTokenValue<T> {
        return typeof value === "function";
    }

    public static uniqueId: () => string = (() => {
        let id = 0;
        return () => {
            id++;
            return id.toString(16);
        };
    })();

    /**
     * Gets a token by ID. Returns undefined if the token was not found.
     * @param id - The ID of the token
     * @returns
     */
    public static getTokenById(id: string): DesignTokenImpl<any> | undefined {
        return DesignTokenImpl.tokensById.get(id);
    }

    /**
     * Token storage by token ID
     */
    private static tokensById = new Map<string, DesignTokenImpl<any>>();

    private getOrCreateSubscriberSet(
        target: HTMLElement | this = this
    ): Set<DesignTokenSubscriber<this>> {
        return (
            this.subscribers.get(target) ||
            (this.subscribers.set(target, new Set()) && this.subscribers.get(target)!)
        );
    }

    constructor(configuration: Required<DesignTokenConfiguration>) {
        super();

        this.name = configuration.name;

        if (configuration.cssCustomPropertyName !== null) {
            this.cssCustomProperty = `--${configuration.cssCustomPropertyName}`;
            this.cssVar = `var(${this.cssCustomProperty})`;
        }

        this.id = DesignTokenImpl.uniqueId();
        DesignTokenImpl.tokensById.set(this.id, this);
    }

    public createCSS(): string {
        return this.cssVar || "";
    }

    public getValueFor(element: HTMLElement): StaticDesignTokenValue<T> {
        const value = DesignTokenNode.getOrCreate(element).get(this);

        if (value !== undefined) {
            return value;
        }

        throw new Error(
            `Value could not be retrieved for token named "${this.name}". Ensure the value is set for ${element} or an ancestor of ${element}.`
        );
    }

    public setValueFor(
        element: HTMLElement,
        value: DesignTokenValue<T> | DesignToken<T>
    ): this {
        this._appliedTo.add(element);
        if (value instanceof DesignTokenImpl) {
            value = this.alias(value);
        }

        DesignTokenNode.getOrCreate(element).set(this, value as DesignTokenValue<T>);
        return this;
    }

    public deleteValueFor(element: HTMLElement): this {
        this._appliedTo.delete(element);

        if (DesignTokenNode.existsFor(element)) {
            DesignTokenNode.getOrCreate(element).delete(this);
        }

        return this;
    }

    public withDefault(value: DesignTokenValue<T> | DesignToken<T>) {
        this.setValueFor(defaultElement, value);

        return this;
    }

    /**
     * Sets the theme inheritance source for an element. See
     * {@link (DesignToken:interface).setThemeParent}.
     */
    public setThemeParent(target: HTMLElement, provider: HTMLElement | null): void {
        DesignTokenImpl.setThemeParent(target, provider);
    }

    public static setThemeParent(
        target: HTMLElement,
        provider: HTMLElement | null
    ): void {
        // Validate before creating a node so that invalid calls leave no trace.
        validateThemeParent(target, provider);
        DesignTokenNode.getOrCreate(target).setThemeParent(provider);
    }

    public subscribe(
        subscriber: DesignTokenSubscriber<this>,
        target?: HTMLElement
    ): void {
        const subscriberSet = this.getOrCreateSubscriberSet(target);

        if (target && !DesignTokenNode.existsFor(target)) {
            DesignTokenNode.getOrCreate(target);
        }

        if (!subscriberSet.has(subscriber)) {
            subscriberSet.add(subscriber);
        }
    }

    public unsubscribe(
        subscriber: DesignTokenSubscriber<this>,
        target?: HTMLElement
    ): void {
        const list = this.subscribers.get(target || this);

        if (list && list.has(subscriber)) {
            list.delete(subscriber);
        }
    }

    /**
     * Notifies subscribers that the value for an element has changed.
     * @param element - The element to emit a notification for
     */
    public notify(element: HTMLElement) {
        const record = Object.freeze({ token: this, target: element });

        if (this.subscribers.has(this)) {
            this.subscribers.get(this)!.forEach(sub => sub.handleChange(record));
        }

        if (this.subscribers.has(element)) {
            this.subscribers.get(element)!.forEach(sub => sub.handleChange(record));
        }
    }

    /**
     * Alias the token to the provided token.
     * @param token - the token to alias to
     */
    private alias(token: DesignToken<T>): DerivedDesignTokenValue<T> {
        return (((target: HTMLElement) =>
            token.getValueFor(target)) as unknown) as DerivedDesignTokenValue<T>;
    }
}

class CustomPropertyReflector {
    public startReflection(token: CSSDesignToken<any>, target: HTMLElement) {
        token.subscribe(this, target);
        this.handleChange({ token, target });
    }

    public stopReflection(token: CSSDesignToken<any>, target: HTMLElement) {
        token.unsubscribe(this, target);
        this.remove(token, target);
    }

    public handleChange(record: DesignTokenChangeRecord<any>) {
        const { token, target } = record;
        this.add(token, target);
    }

    private add(token: CSSDesignToken<any>, target: HTMLElement) {
        PropertyTargetManager.getOrCreate(target).setProperty(
            token.cssCustomProperty,
            this.resolveCSSValue(
                DesignTokenNode.getOrCreate(target).get(token as DesignTokenImpl<any>)
            )
        );
    }

    private remove(token: CSSDesignToken<any>, target: HTMLElement) {
        PropertyTargetManager.getOrCreate(target).removeProperty(token.cssCustomProperty);
    }

    private resolveCSSValue(value: any) {
        return value && typeof value.createCSS === "function" ? value.createCSS() : value;
    }
}

/**
 * A light wrapper around BindingObserver to handle value caching and
 * token notification
 */
class DesignTokenBindingObserver<T extends { createCSS?(): string }> {
    public readonly dependencies = new Set<DesignTokenImpl<any>>();
    private observer: BindingObserver<HTMLElement, DerivedDesignTokenValue<T>>;
    constructor(
        public readonly source: Binding<HTMLElement, DerivedDesignTokenValue<T>>,
        public readonly token: DesignTokenImpl<T>,
        public readonly node: DesignTokenNode
    ) {
        this.observer = Observable.binding(source, this, false);

        // This is a little bit hacky because it's using internal APIs of BindingObserverImpl.
        // BindingObserverImpl queues updates to batch it's notifications which doesn't work for this
        // scenario because the DesignToken.getValueFor API is not async. Without this, using DesignToken.getValueFor()
        // after DesignToken.setValueFor() when setting a dependency of the value being retrieved can return a stale
        // value. Assigning .handleChange to .call forces immediate invocation of this classes handleChange() method,
        // allowing resolution of values synchronously.
        // TODO: https://github.com/microsoft/fast/issues/5110
        (this.observer as any).handleChange = (this.observer as any).call;
    }

    public evaluate(): StaticDesignTokenValue<T> {
        return (this.observer.observe(
            this.node.target,
            defaultExecutionContext
        ) as unknown) as StaticDesignTokenValue<T>;
    }

    public disconnect() {
        this.observer.disconnect();
    }

    /**
     * @internal
     */
    public handleChange() {
        try {
            this.node.store.set(this.token, this.evaluate());
        } catch (e) {
            console.error(e);
        }
    }
}

/**
 * Stores resolved token/value pairs and notifies on changes
 */
class Store {
    private values = new Map<DesignTokenImpl<any>, any>();
    set<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>,
        value: StaticDesignTokenValue<T>
    ) {
        if (this.values.get(token) !== value) {
            this.values.set(token, value);
            Observable.getNotifier(this).notify(token.id);
        }
    }

    get<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>
    ): StaticDesignTokenValue<T> | undefined {
        Observable.track(this, token.id);
        return this.values.get(token);
    }

    delete<T extends { createCSS?(): string }>(token: DesignTokenImpl<T>) {
        this.values.delete(token);
        Observable.getNotifier(this).notify(token.id);
    }

    all() {
        return this.values.entries();
    }
}

const nodeCache = new WeakMap<HTMLElement, DesignTokenNode>();
const childToParent = new WeakMap<DesignTokenNode, DesignTokenNode>();

/**
 * Explicit theme inheritance overrides, keyed by the target element. A missing
 * entry means that the element inherits its theme from its composed DOM parent.
 */
const themeProviders = new WeakMap<HTMLElement, HTMLElement>();

function elementDocument(element: HTMLElement): Document {
    return element.ownerDocument || document;
}

function isElement(value: any): value is HTMLElement {
    return value instanceof HTMLElement;
}

/**
 * Validates a prospective theme parent relationship without mutating any state.
 */
function validateThemeParent(target: HTMLElement, provider: HTMLElement | null): void {
    if (!isElement(target)) {
        throw new TypeError("The theme parent target must be an HTMLElement.");
    }

    if (provider !== null && !isElement(provider)) {
        throw new TypeError("The theme provider must be an HTMLElement or null.");
    }

    if (provider === null) {
        return;
    }

    if (elementDocument(target) !== elementDocument(provider)) {
        throw new Error(
            "A theme provider must belong to the same document as the target."
        );
    }

    if (provider === target) {
        throw new Error("An element cannot be its own theme provider.");
    }

    let current: HTMLElement | null = provider;
    const visited = new Set<HTMLElement>();

    while (current !== null) {
        if (current === target) {
            throw new Error(
                "Setting this theme provider would create a cycle in the theme parent chain."
            );
        }

        if (visited.has(current)) {
            break;
        }

        visited.add(current);
        current = themeProviders.get(current) || composedParent(current);
    }
}

/**
 * A node responsible for setting and getting token values,
 * emitting values to CSS custom properties, and maintaining
 * inheritance structures.
 */
class DesignTokenNode implements Behavior, Subscriber {
    /**
     * Returns a DesignTokenNode for an element.
     * Creates a new instance if one does not already exist for a node,
     * otherwise returns the cached instance
     *
     * @param target - The HTML element to retrieve a DesignTokenNode for
     */
    public static getOrCreate(target: HTMLElement): DesignTokenNode {
        return nodeCache.get(target) || new DesignTokenNode(target);
    }

    /**
     * Determines if a DesignTokenNode has been created for a target
     * @param target - The element to test
     */
    public static existsFor(target: HTMLElement): boolean {
        return nodeCache.has(target);
    }

    /**
     * Searches for and return the nearest parent DesignTokenNode.
     * Null is returned if no node is found or the node provided is for a default element.
     *
     * The parent is determined by the explicit theme provider relationship when one has
     * been set for the node, otherwise by the composed DOM parent chain.
     */
    public static findParent(node: DesignTokenNode): DesignTokenNode | null {
        if (!(defaultElement === node.target)) {
            const provider = themeProviders.get(node.target);

            if (provider !== undefined) {
                const providerNode = DesignTokenNode.getOrCreate(provider);
                // The provider itself has no upstream requirement; it always exists.
                return providerNode;
            }

            let parent = composedParent(node.target);

            while (parent !== null) {
                if (nodeCache.has(parent)) {
                    return nodeCache.get(parent)!;
                }

                parent = composedParent(parent);
            }

            return DesignTokenNode.getOrCreate(defaultElement);
        }

        return null;
    }

    /**
     * Walks the real composed DOM parent chain, including nodes that have not yet been
     * created, looking for the closest explicit value assignment.
     */
    private findComposedAssignedNode<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>
    ): DesignTokenNode | null {
        let parent = composedParent(this.target);

        while (parent !== null) {
            const node = nodeCache.get(parent);
            if (node && node.has(token)) {
                return node;
            }
            parent = composedParent(parent);
        }

        return null;
    }

    /**
     * Finds the closest node with a value explicitly assigned for a token, otherwise null.
     *
     * Resolution follows the effective theme chain (explicit providers, then composed DOM),
     * and stops at the default element when no assignment is found there.
     *
     * @param token - The token to look for
     * @param start - The node to start looking for value assignment
     * @returns
     */
    public static findClosestAssignedNode<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>,
        start: DesignTokenNode
    ): DesignTokenNode | null {
        const seen = new Set<DesignTokenNode>();
        let current: DesignTokenNode | null = start;

        while (current !== null && !seen.has(current)) {
            seen.add(current);

            if (current.has(token)) {
                return current;
            }

            const parent: DesignTokenNode | null = current.parent;

            if (parent === null) {
                return null;
            }

            if (current.target !== defaultElement && parent.target === defaultElement) {
                // Prefer an assignment that exists on the real composed DOM chain when the
                // logical provider chain falls back to the default element.
                const composed = current.findComposedAssignedNode(token);

                if (composed !== null) {
                    return composed;
                }

                return parent;
            }

            current = parent;
        }

        return null;
    }

    /**
     * Responsible for reflecting tokens to CSS custom properties
     */
    public static cssCustomPropertyReflector = new CustomPropertyReflector();

    /**
     * Stores all resolved token values for a node
     */
    public readonly store: Store = new Store();

    /**
     * The parent DesignTokenNode, or null.
     *
     * The parent is resolved lazily from the explicit theme provider relationship (when one
     * is set for the target) or from the composed DOM parent chain. It is intentionally not
     * cached in the child/parent map unless the node has been bound, so that values can still
     * be resolved while an element is detached from the document.
     */
    public get parent(): DesignTokenNode | null {
        if (childToParent.has(this)) {
            return childToParent.get(this)!;
        }

        return DesignTokenNode.findParent(this);
    }

    /**
     * Sets the element that this node inherits its theme from, or null to restore composed
     * DOM inheritance. The relationship is re-wired immediately and any cached resolved values
     * or derived bindings are refreshed.
     */
    public setThemeParent(provider: HTMLElement | null): void {
        validateThemeParent(this.target, provider);

        if (provider === null) {
            themeProviders.delete(this.target);
        } else {
            themeProviders.set(this.target, provider);
        }

        this.reconnectParent();
    }

    /**
     * Re-computes the parent relationship for a bound node and refreshes the entire subtree.
     */
    private reconnectParent(): void {
        if (this.bound) {
            this.rebindParent();
        }
    }

    /**
     * Detaches from any current parent, then attaches to the parent resolved by the current
     * theme relationship, and refreshes the subtree's resolved values, derived bindings and
     * CSS reflection.
     */
    private rebindParent(): void {
        const previous = childToParent.get(this) || null;

        if (previous !== null) {
            previous.removeChild(this);
        }

        const parent = DesignTokenNode.findParent(this);

        if (parent !== null && this.bound) {
            parent.appendChild(this);
        }

        this.refreshSubtree();
    }

    /**
     * All children assigned to the node
     */
    @observable
    private children: Array<DesignTokenNode> = [];

    /**
     * All values explicitly assigned to the node in their raw form
     */
    private assignedValues: Map<DesignTokenImpl<any>, DesignTokenValue<any>> = new Map();

    /**
     * Tokens currently being reflected to CSS custom properties
     */
    private reflecting = new Set<CSSDesignToken<any>>();

    /**
     * Binding observers for assigned and inherited derived values.
     */
    private bindingObservers = new Map<
        DesignTokenImpl<any>,
        DesignTokenBindingObserver<any>
    >();

    /**
     * Derived binding sources for tokens whose observers are suspended while the node
     * is disconnected from the document. Restored on reconnection.
     */
    private suspendedBindingSources = new Map<DesignTokenImpl<any>, any>();

    /**
     * Whether the node is currently attached to a parent and receiving notifications.
     */
    private bound = false;

    /**
     * Emits notifications to token when token values
     * change the DesignTokenNode
     */
    private tokenValueChangeHandler: Subscriber = {
        handleChange: (source: Store, arg: string) => {
            const token = DesignTokenImpl.getTokenById(arg);

            if (token) {
                // Notify any token subscribers
                token.notify(this.target);
                this.updateCSSTokenReflection(source, token);
            }
        },
    };

    private updateCSSTokenReflection(source: Store, token: DesignTokenImpl<any>): void {
        if (DesignTokenImpl.isCSSDesignToken(token)) {
            this.reconcileCSSTokenReflection(token);
        }
    }

    /**
     * Reconciles the CSS reflection for a token based on the *real* composed DOM parent.
     *
     * A CSS custom property only needs to be written to this element when the actual
     * composed DOM parent does not already supply the same value. The logical theme parent
     * may provide the value for token resolution while the physical parent differs (for
     * example a portal element whose theme parent is a panel elsewhere in the DOM), in which
     * case reflection is required.
     */
    private reconcileCSSTokenReflection(token: DesignTokenImpl<any>): void {
        if (!DesignTokenImpl.isCSSDesignToken(token as any)) {
            return;
        }

        const value = this.store.get(token);
        const cssToken = token as CSSDesignToken<any>;
        const reflecting = this.isReflecting(cssToken);
        const physical = this.findPhysicalProvider(token);

        if (value === undefined) {
            if (reflecting) {
                this.stopReflectToCSS(cssToken);
            }
            return;
        }

        // Suppression is decided by what the browser will actually see: the real composed
        // DOM parent chain must already emit the same value, or the explicit theme provider
        // itself must emit it and be placed in the physical ancestor chain of this element
        // (in which case the browser would already inherit that value).
        //
        // A logical provider whose value merely equals the portal's resolved value is not
        // enough: the portal sits under a different physical subtree, so it must emit.
        if (
            physical !== null &&
            physical !== this &&
            physical.store.get(token) === value
        ) {
            if (reflecting) {
                this.stopReflectToCSS(cssToken);
            }
            return;
        }

        if (reflecting && this.resolveFromProviderCoversOutput(token)) {
            this.stopReflectToCSS(cssToken);
            return;
        }

        if (!reflecting) {
            this.reflectToCSS(cssToken);
        } else if (token.cssCustomProperty) {
            // The value may still need rewriting when a reflection is already active.
            DesignTokenNode.cssCustomPropertyReflector.handleChange({
                token: cssToken,
                target: this.target,
            });
        }
    }

    /**
     * Determines whether the explicit theme provider (or an element above it) is physically
     * positioned such that the browser already inherits this token's CSS custom property
     * from it. This is only true when the provider itself is a composed DOM ancestor of the
     * target — for a portal this is normally false, so output is retained.
     */
    private resolveFromProviderCoversOutput(token: DesignTokenImpl<any>): boolean {
        const provider = themeProviders.get(this.target);

        if (provider === undefined) {
            return false;
        }

        if (!composedContains(provider, this.target)) {
            return false;
        }

        let ancestor: HTMLElement | null = provider;

        while (ancestor !== null) {
            const node = nodeCache.get(ancestor);

            if (node && node.isReflecting(token as any)) {
                return node.store.get(token) === this.store.get(token);
            }

            ancestor = composedParent(ancestor);
        }

        return false;
    }

    /**
     * Finds the closest DesignTokenNode on the actual composed DOM parent chain that exposes
     * a value for the given token (either through the CSS custom property it reflects or
     * through its resolution), or null.
     */
    private findPhysicalProvider(token: DesignTokenImpl<any>): DesignTokenNode | null {
        let parent = composedParent(this.target);

        while (parent !== null) {
            const node = nodeCache.get(parent);

            if (node && node.isReflecting(token as any)) {
                return node;
            }

            parent = composedParent(parent);
        }

        return null;
    }

    constructor(public readonly target: HTMLElement | (HTMLElement & FASTElement)) {
        nodeCache.set(target, this);

        // Map store change notifications to token change notifications
        Observable.getNotifier(this.store).subscribe(this.tokenValueChangeHandler);

        if (target instanceof FASTElement) {
            (target as FASTElement).$fastController.addBehaviors([this]);
        } else if (target.isConnected) {
            this.bind();
        }
    }

    /**
     * Checks if a token has been assigned an explicit value the node.
     * @param token - the token to check.
     */
    public has<T extends { createCSS?(): string }>(token: DesignTokenImpl<T>): boolean {
        return this.assignedValues.has(token);
    }

    /**
     * Gets the value of a token for a node
     * @param token - The token to retrieve the value for
     * @returns
     */
    public get<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>
    ): StaticDesignTokenValue<T> | undefined {
        const value = this.store.get(token);

        if (value !== undefined) {
            return value;
        }

        const raw = this.getRaw(token);

        if (raw !== undefined) {
            this.hydrate(token, raw);
            return this.get(token);
        }
    }

    /**
     * Retrieves the raw assigned value of a token from the nearest assigned node.
     * @param token - The token to retrieve a raw value for
     * @returns
     */
    public getRaw<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>
    ): DesignTokenValue<T> | undefined {
        if (this.assignedValues.has(token)) {
            return this.assignedValues.get(token);
        }

        return DesignTokenNode.findClosestAssignedNode(token, this)?.getRaw(token);
    }

    /**
     * Sets a token to a value for a node
     * @param token - The token to set
     * @param value - The value to set the token to
     */
    public set<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>,
        value: DesignTokenValue<T>
    ): void {
        if (DesignTokenImpl.isDerivedDesignTokenValue(this.assignedValues.get(token))) {
            this.tearDownBindingObserver(token);
        }

        this.assignedValues.set(token, value);

        if (DesignTokenImpl.isDerivedDesignTokenValue(value)) {
            this.setupBindingObserver(token, value);
        } else {
            this.store.set(token, value);
        }

        // Update descendants that inherit this token through the theme hierarchy.
        this.notifyDescendants(token);
    }

    /**
     * Re-resolves a token for each descendant that depends on this node for the token.
     */
    private notifyDescendants(token: DesignTokenImpl<any>): void {
        for (const child of this.children) {
            const nearest = DesignTokenNode.findClosestAssignedNode(token, child);
            child.hydrate(token, nearest ? nearest.getRaw(token) : undefined);
            child.updateCSSTokenReflection(child.store, token);
            child.notifyDescendants(token);
        }
    }

    /**
     * Deletes a token value for the node.
     * @param token - The token to delete the value for
     */
    public delete<T extends { createCSS?(): string }>(token: DesignTokenImpl<T>): void {
        this.assignedValues.delete(token);
        this.tearDownBindingObserver(token);
        const upstream = this.getRaw(token);

        if (upstream !== undefined) {
            this.hydrate(token, upstream);
        } else {
            this.store.delete(token);
        }

        this.notifyDescendants(token);
    }

    /**
     * Invoked when the DesignTokenNode.target is attached to the document
     */
    public bind(): void {
        if (!this.bound) {
            this.bound = true;
            this.restoreBindingObservers();
        }

        const parent = DesignTokenNode.findParent(this);
        const current = childToParent.get(this) || null;

        if (parent !== null) {
            // Re-attach even when the parent is unchanged: unbind() removes the node from
            // the parent (dropping its store subscription), so reconnection must restore it.
            parent.appendChild(this);
        } else if (current !== null) {
            current.removeChild(this);
        }

        // Re-check CSS output now that the element is connected again.
        for (const token of this.storedTokens()) {
            this.updateCSSTokenReflection(this.store, token);
        }

        for (const key of this.assignedValues.keys()) {
            key.notify(this.target);
        }
    }

    /**
     * Invoked when the DesignTokenNode.target is detached from the document
     */
    public unbind(): void {
        if (this.bound) {
            this.bound = false;
            const parent = childToParent.get(this) || null;

            if (parent) {
                parent.removeChild(this);
            }

            // Release active upstream subscriptions while disconnected. Values are still
            // resolvable lazily; derived bindings are restored on reconnection.
            for (const token of this.bindingObservers.keys()) {
                this.suspendedBindingSources.set(
                    token,
                    this.bindingObservers.get(token)!.source
                );
                this.tearDownBindingObserver(token);
            }

            for (const token of this.reflecting) {
                this.stopReflectToCSS(token);
            }
        }
    }

    /**
     * Recreates binding observers that were suspended while the node was disconnected.
     */
    private restoreBindingObservers(): void {
        const suspended = this.suspendedBindingSources;
        this.suspendedBindingSources = new Map();

        for (const [token, source] of suspended) {
            if (
                !this.bindingObservers.has(token) &&
                this.assignedValues.has(token) &&
                DesignTokenImpl.isDerivedDesignTokenValue(this.assignedValues.get(token))
            ) {
                this.setupBindingObserver(token, source);
            }
        }
    }

    /**
     * Appends a child to a parent DesignTokenNode.
     * @param child - The child to append to the node
     */
    public appendChild(child: DesignTokenNode): void {
        const existing = childToParent.get(child) || null;

        if (existing) {
            existing.removeChild(child);
        }

        // Children that are logically contained by the new child (through the actual DOM)
        // must be re-parented under it. Compute this before inserting the child itself. A
        // descendant that has its own explicit theme provider only follows that provider.
        const reParent = this.children.filter(
            x =>
                x !== child &&
                child.contains(x) &&
                (themeProviders.get(x.target) === undefined ||
                    themeProviders.get(x.target) === child.target)
        );

        childToParent.set(child, this);
        this.children.push(child);

        reParent.forEach(x => child.appendChild(x));

        Observable.getNotifier(this.store).subscribe(child);

        child.refreshFromProvider(this);
    }

    /**
     * Recomputes the values, derived bindings and CSS reflection for this node and its
     * descendants when its provider changes.
     */
    private refreshFromProvider(provider: DesignTokenNode): void {
        const tokens = new Set<DesignTokenImpl<any>>();

        for (const [token] of provider.store.all()) {
            tokens.add(token);
        }

        for (const token of this.storedTokens()) {
            tokens.add(token);
        }

        for (const token of tokens) {
            const nearest = DesignTokenNode.findClosestAssignedNode(token, this);
            this.hydrate(token, nearest ? nearest.getRaw(token) : undefined);
            this.updateCSSTokenReflection(this.store, token);
        }

        this.refreshDerivedBindings();

        for (const child of this.children) {
            child.refreshFromProvider(provider);
        }
    }

    /**
     * Re-evaluates derived bindings whose dependencies may have moved to a new provider.
     */
    private refreshDerivedBindings(): void {
        // Snapshot the tokens first: re-creating an observer deletes and re-adds its entry
        // in the map, and iterating a live Map would then re-visit the re-added key forever.
        const tokens = [...this.bindingObservers.keys()];

        for (const token of tokens) {
            const observer = this.bindingObservers.get(token);

            if (observer === undefined) {
                continue;
            }

            const raw = this.assignedValues.get(token);

            if (DesignTokenImpl.isDerivedDesignTokenValue(raw)) {
                this.tearDownBindingObserver(token);
                this.setupBindingObserver(token, raw as any);
            } else {
                // Inherited derived values must track the new provider.
                const upstream = this.getRaw(token);

                if (DesignTokenImpl.isDerivedDesignTokenValue(upstream)) {
                    observer.handleChange();
                }
            }
        }
    }

    /**
     * Recomputes this node and its descendants after a theme relationship change.
     */
    private refreshSubtree(): void {
        const tokens = this.storedTokens();
        const parent = DesignTokenNode.findParent(this);

        if (parent) {
            for (const [token] of parent.store.all()) {
                tokens.add(token);
            }
        }

        for (const token of tokens) {
            this.hydrate(token, this.getRaw(token));
            this.updateCSSTokenReflection(this.store, token);
        }

        this.refreshDerivedBindings();

        for (const child of this.children) {
            child.refreshSubtree();
        }
    }

    /**
     * Removes a child from a node.
     * @param child - The child to remove.
     */
    public removeChild(child: DesignTokenNode): boolean {
        const childIndex = this.children.indexOf(child);

        if (childIndex !== -1) {
            this.children.splice(childIndex, 1);
        }

        Observable.getNotifier(this.store).unsubscribe(child);

        if (childToParent.get(child) !== this) {
            return false;
        }

        const deleted = childToParent.delete(child);

        for (const token of this.storedTokens()) {
            const nearest = DesignTokenNode.findClosestAssignedNode(token, child);
            child.hydrate(token, nearest ? nearest.getRaw(token) : undefined);
            // Need to start reflecting any assigned values that were previously inherited
            child.refreshAfterRemoval(token);
        }

        return deleted;
    }

    /**
     * Returns the set of tokens for which this node has a resolved value.
     */
    private storedTokens(): Set<DesignTokenImpl<any>> {
        const tokens = new Set<DesignTokenImpl<any>>();
        for (const [token] of this.store.all()) {
            tokens.add(token);
        }
        for (const [token] of this.assignedValues) {
            tokens.add(token);
        }
        return tokens;
    }

    /**
     * Reconciles a token after a node has been detached from its provider.
     */
    private refreshAfterRemoval(token: DesignTokenImpl<any>): void {
        if (DesignTokenImpl.isCSSDesignToken(token as any)) {
            this.updateCSSTokenReflection(this.store, token);
        }
    }

    /**
     * Tests whether a provided node is contained by
     * the calling node.
     * @param test - The node to test
     */
    public contains(test: DesignTokenNode): boolean {
        return composedContains(this.target, test.target);
    }

    /**
     * Instructs the node to reflect a design token for the provided token.
     * @param token - The design token to reflect
     */
    public reflectToCSS(token: CSSDesignToken<any>) {
        if (!this.isReflecting(token)) {
            this.reflecting.add(token);
            DesignTokenNode.cssCustomPropertyReflector.startReflection(
                token,
                this.target
            );
        }
    }

    /**
     * Stops reflecting a DesignToken to CSS
     * @param token - The design token to stop reflecting
     */
    public stopReflectToCSS(token: CSSDesignToken<any>) {
        if (this.isReflecting(token)) {
            this.reflecting.delete(token);

            DesignTokenNode.cssCustomPropertyReflector.stopReflection(token, this.target);
        }
    }

    /**
     * Determines if a token is being reflected to CSS for a node.
     * @param token - The token to check for reflection
     * @returns
     */
    public isReflecting(token: CSSDesignToken<any>): boolean {
        return this.reflecting.has(token);
    }

    /**
     * Handle changes to upstream tokens
     * @param source - The parent DesignTokenNode
     * @param property - The token ID that changed
     */
    public handleChange(source: Store, property: string) {
        const token = DesignTokenImpl.getTokenById(property);

        if (!token) {
            return;
        }

        this.hydrate(token, this.getRaw(token));
        this.updateCSSTokenReflection(this.store, token);
    }

    /**
     * Hydrates a token with a DesignTokenValue, making retrieval available.
     * @param token - The token to hydrate
     * @param value - The value to hydrate
     */
    public hydrate<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>,
        value: DesignTokenValue<T>
    ) {
        if (!this.has(token)) {
            if (value === undefined) {
                if (this.bindingObservers.has(token)) {
                    this.tearDownBindingObserver(token);
                }

                if (this.store.get(token) !== undefined) {
                    this.store.delete(token);
                }
                return;
            }

            const observer = this.bindingObservers.get(token);

            if (DesignTokenImpl.isDerivedDesignTokenValue(value)) {
                if (observer) {
                    // If the binding source doesn't match, we need
                    // to update the binding
                    if ((observer.source as any) !== value) {
                        this.tearDownBindingObserver(token);
                        this.setupBindingObserver(token, value);
                    }
                } else {
                    this.setupBindingObserver(token, value);
                }
            } else {
                if (observer) {
                    this.tearDownBindingObserver(token);
                }

                this.store.set(token, value as StaticDesignTokenValue<T>);
            }
        }
    }

    /**
     * Sets up a binding observer for a derived token value that notifies token
     * subscribers on change.
     *
     * @param token - The token to notify when the binding updates
     * @param source - The binding source
     */
    private setupBindingObserver<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>,
        source: DerivedDesignTokenValue<T>
    ): DesignTokenBindingObserver<T> {
        const binding = new DesignTokenBindingObserver(source as any, token, this);

        this.bindingObservers.set(token, binding);

        // Evaluate immediately so that synchronous retrieval returns a value.
        binding.handleChange();
        return binding;
    }

    /**
     * Tear down a binding observer for a token.
     */
    private tearDownBindingObserver<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>
    ): boolean {
        if (this.bindingObservers.has(token)) {
            this.bindingObservers.get(token)!.disconnect();
            this.bindingObservers.delete(token);
            return true;
        }

        return false;
    }
}
/* eslint-disable @typescript-eslint/no-unused-vars */
function create<T extends Function>(
    nameOrConfig: string | DesignTokenConfiguration
): never;
function create<T extends undefined | void>(
    nameOrConfig: string | DesignTokenConfiguration
): never;
function create<
    T extends
        | string
        | number
        | boolean
        | symbol
        | any[]
        | Uint8Array
        | ({ createCSS?(): string } & Record<PropertyKey, any>)
        | null
>(nameOrConfig: string): CSSDesignToken<T>;
function create<
    T extends
        | string
        | number
        | boolean
        | symbol
        | any[]
        | Uint8Array
        | ({ createCSS?(): string } & Record<PropertyKey, any>)
        | null
>(
    nameOrConfig:
        | Omit<DesignTokenConfiguration, "cssCustomPropertyName">
        | (DesignTokenConfiguration & Record<"cssCustomPropertyName", string>)
): CSSDesignToken<T>;
function create<
    T extends string | number | boolean | symbol | {} | any[] | Uint8Array | null
>(
    nameOrConfig: DesignTokenConfiguration & Record<"cssCustomPropertyName", null>
): DesignToken<T>;
function create<T>(nameOrConfig: string | DesignTokenConfiguration): any {
    return DesignTokenImpl.from(nameOrConfig);
}
/* eslint-enable @typescript-eslint/no-unused-vars */
/**
 * Factory object for creating {@link (DesignToken:interface)} instances.
 * @public
 */
export const DesignToken = Object.freeze({
    create,

    /**
     * Informs DesignToken that an HTMLElement for which tokens have
     * been set has been connected to the document.
     *
     * The browser does not provide a reliable mechanism to observe an HTMLElement's connectedness
     * in all scenarios, so invoking this method manually is necessary when:
     *
     * 1. Token values are set for an HTMLElement.
     * 2. The HTMLElement does not inherit from FASTElement.
     * 3. The HTMLElement is not connected to the document when token values are set.
     *
     * @param element - The element to notify
     * @returns - true if notification was successful, otherwise false.
     */
    notifyConnection(element: HTMLElement): boolean {
        if (!element.isConnected || !DesignTokenNode.existsFor(element)) {
            return false;
        }

        DesignTokenNode.getOrCreate(element).bind();

        return true;
    },

    /**
     * Informs DesignToken that an HTMLElement for which tokens have
     * been set has been disconnected to the document.
     *
     * The browser does not provide a reliable mechanism to observe an HTMLElement's connectedness
     * in all scenarios, so invoking this method manually is necessary when:
     *
     * 1. Token values are set for an HTMLElement.
     * 2. The HTMLElement does not inherit from FASTElement.
     *
     * @param element - The element to notify
     * @returns - true if notification was successful, otherwise false.
     */
    notifyDisconnection(element: HTMLElement): boolean {
        if (element.isConnected || !DesignTokenNode.existsFor(element)) {
            return false;
        }

        DesignTokenNode.getOrCreate(element).unbind();
        return true;
    },

    /**
     * Sets the element that a target element's theme is inherited from.
     *
     * Menu surfaces and floating property editors are commonly placed under `body` while
     * visually belonging to the panel that opened them. Setting an explicit theme parent
     * redirects design token resolution (and any derived values or aliases) for the target
     * and its descendants to the provider, while still writing the CSS custom properties
     * required to override the target's actual DOM position.
     *
     * Passing `null` removes the explicit provider and restores composed DOM inheritance.
     *
     * @param target - The element whose theme inheritance source should be changed.
     * @param provider - The element to inherit the theme from, or `null` to restore the
     * existing composed DOM inheritance.
     */
    setThemeParent(target: HTMLElement, provider: HTMLElement | null): void {
        DesignTokenImpl.setThemeParent(target, provider);
    },

    /**
     * Registers and element or document as a DesignToken root.
     * {@link CSSDesignToken | CSSDesignTokens} with default values assigned via
     * {@link (DesignToken:interface).withDefault} will emit CSS custom properties to all
     * registered roots.
     * @param target - The root to register
     */
    registerRoot(target: HTMLElement | Document = defaultElement) {
        RootStyleSheetTarget.registerRoot(target);
    },

    /**
     * Unregister an element or document as a DesignToken root.
     * @param target - The root to deregister
     */
    unregisterRoot(target: HTMLElement | Document = defaultElement) {
        RootStyleSheetTarget.unregisterRoot(target);
    },
});
/* eslint-enable @typescript-eslint/no-non-null-assertion */
