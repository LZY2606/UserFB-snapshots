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
        this.handleChange();
    }

    public disconnect() {
        this.observer.disconnect();
    }

    /**
     * @internal
     */
    public handleChange() {
        try {
            this.node.store.set(
                this.token,

                (this.observer.observe(
                    this.node.target,
                    defaultExecutionContext
                ) as unknown) as StaticDesignTokenValue<T>
            );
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
     */
    public static findParent(node: DesignTokenNode): DesignTokenNode | null {
        if (!(defaultElement === node.target)) {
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
     * Validates and applies an explicit theme inheritance source for a target.
     *
     * When `provider` is an element, the target (and every node that inherits
     * theme values through it) resolves token values and derived dependencies
     * through the provider's theme chain instead of the real composed DOM parent
     * chain. Passing `null` removes the explicit source and restores composed DOM
     * inheritance.
     *
     * Self references, cross-document relationships and chains that would form a
     * cycle in the effective theme parent graph throw before any relationship or
     * value is changed.
     *
     * @param target - The element whose theme inheritance is overridden
     * @param provider - The element that supplies the theme, or null to clear
     */
    public static setThemeParent(
        target: HTMLElement,
        provider: HTMLElement | null
    ): void {
        if (!DesignTokenNode.isThemeElement(target)) {
            throw new TypeError(
                "DesignToken.setThemeParent: \"target\" must be an HTMLElement."
            );
        }

        if (provider !== null) {
            if (!DesignTokenNode.isThemeElement(provider)) {
                throw new TypeError(
                    "DesignToken.setThemeParent: \"provider\" must be an HTMLElement or null."
                );
            }

            if (target === provider) {
                throw new Error(
                    "DesignToken.setThemeParent: target and provider must be different elements; an element cannot be its own theme parent."
                );
            }

            if (target.ownerDocument !== provider.ownerDocument) {
                throw new Error(
                    "DesignToken.setThemeParent: target and provider must be elements in the same document."
                );
            }
        }

        const targetNode = DesignTokenNode.getOrCreate(target);
        const providerNode =
            provider === null ? null : DesignTokenNode.getOrCreate(provider);

        // Validate the effective chain that would result before mutating the
        // explicit relation. For a cleared provider the candidate edge is the
        // node's real composed DOM parent.
        const candidateParent =
            providerNode ?? DesignTokenNode.findParent(targetNode);

        DesignTokenNode.assertThemeChainIsAcyclic(targetNode, candidateParent);

        targetNode.explicitThemeParent = providerNode;

        // Drop the previous tree link with bookkeeping only: the legacy
        // removeChild() re-hydrates inherited tokens while the link is already
        // deleted, which briefly resolves through the fallback default chain and
        // can notify subscribers with intermediate values. The subsequent bind()
        // attaches to the new effective parent and re-resolves every token.
        targetNode.detachFromParent();
        targetNode.bind();
        targetNode.reconcileCSSReflection();
    }

    /**
     * Removes this node's link to its current parent DesignTokenNode, including
     * the store subscription, without re-hydrating or notifying token values.
     */
    public detachFromParent(): void {
        const parent = childToParent.get(this);

        if (!parent) {
            return;
        }

        const childIndex = parent.children.indexOf(this);

        if (childIndex !== -1) {
            parent.children.splice(childIndex, 1);
        }

        Observable.getNotifier(parent.store).unsubscribe(this);
        childToParent.delete(this);
    }

    /**
     * Determines whether a value looks like an element that can participate in
     * theme inheritance (an Element node with an owner document).
     */
    private static isThemeElement(value: unknown): value is HTMLElement {
        return (
            typeof value === "object" &&
            value !== null &&
            (value as Node).nodeType === 1 &&
            typeof (value as HTMLElement).ownerDocument === "object"
        );
    }

    /**
     * Walks the effective theme parent chain produced by replacing `start`'s
     * outgoing edge with `candidate` and throws when the chain repeats a node,
     * which would indicate a theme parent cycle.
     */
    private static assertThemeChainIsAcyclic(
        start: DesignTokenNode,
        candidate: DesignTokenNode | null
    ): void {
        const visited = new Set<DesignTokenNode>();
        let current: DesignTokenNode | null = start;
        let candidateConsumed = false;

        while (current !== null) {
            if (visited.has(current)) {
                throw new Error(
                    "DesignToken.setThemeParent: the effective theme parent chain would contain a cycle."
                );
            }

            visited.add(current);

            if (!candidateConsumed) {
                candidateConsumed = true;
                current = candidate;
                continue;
            }

            current =
                current.explicitThemeParent ?? DesignTokenNode.findParent(current);
        }
    }

    /**
     * Finds the closest node with a value explicitly assigned for a token, otherwise null.
     * @param token - The token to look for
     * @param start - The node to start looking for value assignment
     * @returns
     */
    public static findClosestAssignedNode<T extends { createCSS?(): string }>(
        token: DesignTokenImpl<T>,
        start: DesignTokenNode
    ): DesignTokenNode | null {
        let current: DesignTokenNode | null = start;
        do {
            if (current.has(token)) {
                return current;
            }

            current = current.parent
                ? current.parent
                : current.target !== defaultElement
                ? DesignTokenNode.getOrCreate(defaultElement)
                : null;
        } while (current !== null);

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
     */
    public get parent(): DesignTokenNode | null {
        return childToParent.get(this) || null;
    }

    /**
     * The explicit theme inheritance source assigned via
     * {@link DesignToken.setThemeParent}. When null, theme values are inherited
     * through the real composed DOM parent chain. This relation survives
     * disconnect/reconnect lifecycle operations.
     */
    private explicitThemeParent: DesignTokenNode | null = null;

    /**
     * Returns the node that supplies theme values for this node. The explicit
     * theme parent takes precedence over the composed DOM chain.
     */
    public getEffectiveParent(): DesignTokenNode | null {
        return this.explicitThemeParent ?? DesignTokenNode.findParent(this);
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
        if (!DesignTokenImpl.isCSSDesignToken(token)) {
            return;
        }

        const reflecting = this.isReflecting(token);
        const sourceValue = source.get(token);

        // Reflection deduplication must be based on the *real composed DOM parent
        // chain*, not the logical theme parent. A node whose theme parent is an
        // explicit provider that lives elsewhere in the DOM (for example a portal
        // mounted directly under <body> and themed by a panel) cannot rely on the
        // logical provider's CSS custom properties reaching it through CSS
        // inheritance, so it must emit its own properties whenever the physical
        // ancestor chain does not already supply the same value.
        const physicalParent = DesignTokenNode.findParent(this);

        if (physicalParent) {
            const inheritedValue = physicalParent.get(token);

            if (inheritedValue !== undefined && inheritedValue === sourceValue) {
                if (reflecting) {
                    this.stopReflectToCSS(token);
                }
            } else if (!reflecting) {
                this.reflectToCSS(token);
            }
        } else if (!reflecting) {
            this.reflectToCSS(token);
        }
    }

    /**
     * Re-evaluates CSS reflection for every token currently known to this node.
     * This is used after the explicit theme parent relation changes or the node
     * reconnects/moves, so redundant custom properties are removed and properties
     * that are needed to override the physical DOM theme are written.
     */
    public reconcileCSSReflection(): void {
        const tokens = new Set<DesignTokenImpl<any>>();

        for (const token of this.assignedValues.keys()) {
            tokens.add(token);
        }

        for (const [token] of this.store.all()) {
            tokens.add(token);
        }

        for (const token of this.reflecting) {
            tokens.add(token as DesignTokenImpl<any>);
        }

        for (const token of tokens) {
            this.updateCSSTokenReflection(this.store, token);
        }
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
    }

    /**
     * Deletes a token value for the node.
     * @param token - The token to delete the value for
     */
    public delete<T extends { createCSS?(): string }>(token: DesignTokenImpl<T>): void {
        this.assignedValues.delete(token);
        this.tearDownBindingObserver(token);
        const upstream = this.getRaw(token);

        if (upstream) {
            this.hydrate(token, upstream);
        } else {
            this.store.delete(token);
        }
    }

    /**
     * Re-resolves every token this node has already interacted with against the
     * current effective theme chain. Tokens with an explicit local assignment
     * are left untouched so local overrides always win. This ensures that after
     * the theme parent is re-specified (or the node reconnects), already read
     * or subscribed derived tokens move to the new dependency chain instead of
     * keeping cached values from the previous provider.
     */
    public reresolveInheritedTokens(): void {
        const tokens = new Set<DesignTokenImpl<any>>();

        for (const [token] of this.store.all()) {
            tokens.add(token);
        }

        for (const token of this.bindingObservers.keys()) {
            tokens.add(token);
        }

        for (const token of tokens) {
            if (this.has(token)) {
                continue;
            }

            this.hydrate(token, this.getRaw(token) as DesignTokenValue<any>);
        }
    }

    /**
     * Invoked when the DesignTokenNode.target is attached to the document.
     */
    public bind(): void {
        const parent = this.getEffectiveParent();

        if (parent) {
            parent.appendChild(this);
        }

        this.reresolveInheritedTokens();

        for (const key of this.assignedValues.keys()) {
            key.notify(this.target);
        }

        // The physical DOM chain may have changed (or the node is reconnecting
        // after a disconnect), so re-check which token properties must be
        // emitted or removed.
        this.reconcileCSSReflection();
    }

    /**
     * Invoked when the DesignTokenNode.target is detached from the document
     */
    public unbind(): void {
        if (this.parent) {
            const parent = childToParent.get(this)!;
            parent.removeChild(this);
        }
        for (const token of this.bindingObservers.keys()) {
            this.tearDownBindingObserver(token);
        }
    }

    /**
     * Appends a child to a parent DesignTokenNode.
     * @param child - The child to append to the node
     */
    public appendChild(child: DesignTokenNode): void {
        if (child.parent) {
            childToParent.get(child)!.removeChild(child);
        }
        const reParent = this.children.filter(x => child.contains(x));

        childToParent.set(child, this);
        this.children.push(child);

        reParent.forEach(x => child.appendChild(x));

        Observable.getNotifier(this.store).subscribe(child);

        // How can we not notify *every* subscriber?
        for (const [token, value] of this.store.all()) {
            child.hydrate(
                token,
                this.bindingObservers.has(token) ? this.getRaw(token) : value
            );
            // Need to stop reflecting any tokens that can now be inherited
            child.updateCSSTokenReflection(child.store, token);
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

        if (child.parent !== this) {
            return false;
        }
        const deleted = childToParent.delete(child);

        for (const [token] of this.store.all()) {
            child.hydrate(token, child.getRaw(token));
            // Need to start reflecting any assigned values that were previously inherited
            child.updateCSSTokenReflection(child.store, token);
        }
        return deleted;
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
     * Overrides the theme inheritance source for an element and the descendants
     * that inherit theme values through it.
     *
     * By default a DesignTokenNode inherits values from its nearest tracked
     * ancestor in the real composed DOM tree (and ultimately the token's
     * default value). This API points `target`'s theme parent at `provider`,
     * which may live anywhere in the same document - for example a floating
     * menu or property editor that is physically appended to `document.body`
     * but should continue to inherit the theme of the panel that opened it.
     *
     * Value resolution (including derived functions and token aliases) and CSS
     * custom property reflection are recomputed against the new theme
     * environment. Reflection deduplication still compares against the real
     * composed DOM parent chain, so a portal emits its own custom properties
     * whenever the physical ancestors cannot supply the same values through
     * CSS inheritance, and redundant properties are removed once the physical
     * chain provides them.
     *
     * Pass `null` to remove the explicit source and restore composed DOM
     * inheritance, including removal of any portal-only reflected styles.
     *
     * Self references, elements from different documents and theme parent
     * chains that contain a cycle throw and leave the previous relationships
     * and values intact.
     *
     * @param target - The element whose theme inheritance is redirected
     * @param provider - The element that supplies the theme, or null to clear
     */
    setThemeParent(target: HTMLElement, provider: HTMLElement | null): void {
        DesignTokenNode.setThemeParent(target, provider);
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
