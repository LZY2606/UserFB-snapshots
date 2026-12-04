/* PopupSession | logical popup layer tree for Modal & Dropdown
--------------------------------------------------------------- */
import {
  getDocument,
  getDocumentBody,
  hasClass,
  isElement,
  isHTMLElement,
  isNode,
  keyArrowDown,
  keyArrowUp,
  keyEscape,
  keyTab,
  keydownEvent,
  querySelectorAll,
} from "@thednp/shorty";

import { addListener, removeListener } from "@thednp/event-listener";

import showClass from "~/strings/showClass";
import modalComponent from "~/strings/modalComponent";
import dropdownComponent from "~/strings/dropdownComponent";
import { resetScrollbar, setScrollbar } from "~/util/scrollbar";

// TYPES
// =====
export type SessionComponent = {
  name: string;
  element: HTMLElement;
  show(): void;
  hide(): void;
  dispose(): void;
  open?: boolean;
  menu?: HTMLElement;
  parentElement?: HTMLElement;
  options?: {
    backdrop?: boolean | "static";
    keyboard?: boolean;
  };
  _sessionSilent?: boolean;
  _sessionDetachNative?: () => void;
};

export type AttachOptions = {
  parent?: SessionComponent | null;
  returnFocus?: HTMLElement | null;
};

type LayerState = {
  instance: SessionComponent;
  parent: LayerState | null;
  children: Set<LayerState>;
  returnFocus: HTMLElement | null;
  popup: HTMLElement;
  hideTarget: HTMLElement;
  doc: Document;
  order: number;
  shown: boolean;
  previousActive: Element | null;
  hideEventType: string;
  nativeHide: (() => void) | null;
  nativeShow: (() => void) | null;
  nativeDispose: (() => void) | null;
};

type DocState = {
  bodyStyles: { overflow: string; paddingRight: string } | null;
  backdrop: HTMLElement | null;
  locked: boolean;
};

const FOCUSABLE_SELECTOR =
  'a[href], button, input, textarea, select, details, [tabindex]:not([tabindex="-1"])';

// module-wide registry: an instance may belong to a single session only
const registry = new WeakMap<SessionComponent, PopupSession>();

const isModal = (instance: SessionComponent) =>
  instance.name === modalComponent;
const isDropdown = (instance: SessionComponent) =>
  instance.name === dropdownComponent;

export const layerPopup = (instance: SessionComponent): HTMLElement =>
  isDropdown(instance) && instance.menu ? instance.menu : instance.element;

const layerIsOpen = (layer: LayerState): boolean => {
  const { instance } = layer;
  return isDropdown(instance)
    ? instance.open === true
    : hasClass(instance.element, showClass);
};

const isDocumentNode = (node: ParentNode): node is Document =>
  isNode(node) && (node as Node).nodeType === 9;

const isFocusable = (el: Element): el is HTMLElement => {
  if (!isHTMLElement(el) || !el.isConnected) return false;
  if (el.hasAttribute("disabled") || el.hasAttribute("aria-hidden")) {
    return false;
  }
  if (el.classList && el.classList.contains("disabled")) return false;
  const win = el.ownerDocument.defaultView;
  const style = win ? win.getComputedStyle(el) : null;
  if (style && (style.display === "none" || style.visibility === "hidden")) {
    return false;
  }
  return true;
};

const focusCandidates = (container: HTMLElement): HTMLElement[] =>
  [...querySelectorAll<HTMLElement>(FOCUSABLE_SELECTOR, container)].filter(
    isFocusable,
  );

const safeFocus = (target: Element | null | undefined): boolean => {
  if (!target || !isElement(target) || !target.isConnected) return false;
  if (!isHTMLElement(target) || target.hasAttribute("disabled")) return false;
  try {
    target.focus();
  } catch {
    return false;
  }
  return target.ownerDocument.activeElement === target;
};

/**
 * Creates an optional logical tree of popup layers (`Modal`, `Dropdown`).
 * Components not attached to any session keep their original behaviour.
 */
export default class PopupSession {
  private layers = new Map<SessionComponent, LayerState>();
  private roots = new Set<LayerState>();
  private orderCounter = 0;
  private docs = new Map<Document, DocState>();
  private keyHandlers = new Map<Document, (e: KeyboardEvent) => void>();
  private compositionNode: Node | null = null;
  private disposed = false;

  /**
   * Adds a component instance to the session as a logical popup layer.
   *
   * @param instance a `Modal` or `Dropdown` instance
   * @param options parent layer instance (or `null`) and optional focus target
   */
  attach(instance: SessionComponent, options: AttachOptions = {}) {
    if (this.disposed) throw Error("PopupSession: session is disposed");
    if (!instance || !isElement(instance.element)) {
      throw Error("PopupSession.attach: invalid component instance");
    }
    if (!isModal(instance) && !isDropdown(instance)) {
      throw Error("PopupSession.attach: only Modal and Dropdown are supported");
    }
    const existing = registry.get(instance);
    if (existing) {
      throw Error(
        existing === this
          ? "PopupSession.attach: instance already attached to this session"
          : "PopupSession.attach: instance already attached to another session",
      );
    }
    const parentLayer = options.parent
      ? this.requireLayer(options.parent)
      : null;
    if (parentLayer) {
      // reject any chain that would point back to the new layer
      let cursor: LayerState | null = parentLayer;
      while (cursor) {
        if (cursor.instance === instance) {
          throw Error("PopupSession.attach: the parent chain would form a cycle");
        }
        cursor = cursor.parent;
      }
    }
    if (
      options.returnFocus !== undefined && options.returnFocus !== null &&
      !isHTMLElement(options.returnFocus)
    ) {
      throw Error("PopupSession.attach: returnFocus must be an HTMLElement");
    }

    const popup = layerPopup(instance);
    const layer: LayerState = {
      instance,
      parent: parentLayer,
      children: new Set(),
      returnFocus: options.returnFocus || null,
      popup,
      hideTarget: isDropdown(instance) && instance.parentElement
        ? instance.parentElement
        : instance.element,
      doc: getDocument(popup),
      order: ++this.orderCounter,
      shown: false,
      previousActive: getDocument(popup).activeElement || null,
      hideEventType: `hide.bs.${isDropdown(instance) ? "dropdown" : "modal"}`,
      nativeHide: instance.hide.bind(instance),
      nativeShow: instance.show.bind(instance),
      nativeDispose: instance.dispose.bind(instance),
    };

    if (parentLayer) parentLayer.children.add(layer);
    else this.roots.add(layer);
    this.layers.set(instance, layer);
    registry.set(instance, this);

    // intercept the component lifecycle so every show/hide/dispose
    // goes through the session relationship
    instance.show = () => this.sessionShow(layer);
    instance.hide = () => this.sessionHide(layer);
    instance.dispose = () => this.sessionDispose(layer);

    if (layerIsOpen(layer)) {
      // the native document handlers would duplicate the session routing
      instance._sessionDetachNative?.();
      this.onShown(layer);
    }
    return this;
  }

  /**
   * Moves the actual popup node of a layer into `container`.
   * Dropdowns move the menu while keeping their toggle button in place.
   * Logical descendants physically contained in the moved node travel
   * with it; portal descendants stay where they were.
   */
  relocate(instance: SessionComponent, container: ParentNode) {
    const layer = this.requireLayer(instance);
    if (!isNode(container)) {
      throw Error("PopupSession.relocate: container must be a document node");
    }
    const targetDoc = isDocumentNode(container)
      ? container
      : (container as Node).ownerDocument;
    if (!targetDoc) {
      throw Error("PopupSession.relocate: container has no owner document");
    }

    const oldDocs = new Set<Document>();
    this.collectSubtree(layer).forEach((target) => oldDocs.add(target.doc));

    const physicallyInside = new Set<LayerState>();
    this.forEachDescendant(layer, (child) => {
      if (layer.popup.contains(child.popup)) physicallyInside.add(child);
    });

    container.appendChild(layer.popup);

    // refresh document ownership; portal descendants keep their document
    layer.doc = layer.popup.ownerDocument;
    this.forEachDescendant(layer, (child) => {
      if (physicallyInside.has(child)) {
        child.doc = child.popup.ownerDocument;
      }
    });

    oldDocs.add(layer.doc);
    oldDocs.forEach((doc) => this.rebalanceDocument(doc));
    return this;
  }

  /**
   * Tears down the session and forcibly closes/disposes every layer.
   * No cancelable hide events are dispatched and other sessions are untouched.
   */
  dispose() {
    if (this.disposed) return;
    this.disposed = true;

    const all: LayerState[] = [];
    this.roots.forEach((root) => {
      this.collectSubtree(root).forEach((layer) => all.push(layer));
    });

    all.forEach((layer) => this.forceClose(layer));
    all.forEach((layer) => {
      const nativeDispose = layer.nativeDispose;
      this.restoreNative(layer);
      nativeDispose!();
      this.detachLayer(layer);
    });

    this.docs.forEach((state, doc) => this.releaseDocument(doc, state));
    this.docs.clear();
    this.keyHandlers.clear();
    this.compositionNode = null;
    this.layers.clear();
    this.roots.clear();
  }

  // SESSION LIFECYCLE
  // =================
  private sessionShow(layer: LayerState) {
    if (this.disposed) return;
    if (layer.shown || layerIsOpen(layer)) return;
    layer.previousActive = layer.doc.activeElement || null;
    this.ensureDoc(layer.doc);
    layer.nativeShow!();
    if (layerIsOpen(layer)) this.onShown(layer);
  }

  private sessionHide(layer: LayerState) {
    if (this.disposed || !layer.shown) return;
    this.requestSubtreeHide(layer, true);
  }

  private sessionDispose(layer: LayerState) {
    if (this.disposed) return;
    const subtree = this.collectSubtree(layer);
    // force-close descendants first, then the layer itself; no cancelable events
    [...subtree].reverse().forEach((target) => this.forceClose(target));
    subtree.forEach((target) => {
      const nativeDispose = target.nativeDispose;
      this.restoreNative(target);
      nativeDispose!();
      this.unlinkLayer(target);
    });
    const docs = new Set<Document>();
    subtree.forEach((target) => docs.add(target.doc));
    docs.forEach((doc) => this.rebalanceDocument(doc));
  }

  private onShown(layer: LayerState) {
    if (layer.shown) return;
    layer.shown = true;
    layer.order = ++this.orderCounter;
    layer.doc = layer.popup.ownerDocument;
    this.ensureDoc(layer.doc);
    this.applyScrollLock(layer.doc);
    this.attachKeyHandler(layer.doc);
  }

  private onHidden(layer: LayerState) {
    if (!layer.shown) return;
    layer.shown = false;
    this.releaseCompositionIfInside(layer.popup);
    this.rebalanceDocument(layer.doc);
  }

  // SUBTREE HIDE SEQUENCE
  // =====================
  private collectSubtree(layer: LayerState): LayerState[] {
    const chain: LayerState[] = [];
    const walk = (current: LayerState) => {
      [...current.children].forEach(walk);
      chain.push(current);
    };
    walk(layer);
    return chain;
  }

  /**
   * Emits each open layer's existing cancelable hide event once,
   * deepest first. A fresh event object is created for every attempt,
   * so a veto removed before retrying cannot poison the next attempt.
   */
  private requestSubtreeHide(
    layer: LayerState,
    restoreFocus: boolean,
  ): boolean {
    const chain = this.collectSubtree(layer).filter((target) => target.shown);
    if (!chain.length) return true;

    for (const target of chain) {
      const view = target.hideTarget.ownerDocument.defaultView;
      const event = new view!.CustomEvent(target.hideEventType, {
        bubbles: true,
        cancelable: true,
      });
      target.hideTarget.dispatchEvent(event);
      if (event.defaultPrevented) {
        // whole close stays untouched and this Escape reaches no ancestor
        return false;
      }
    }

    chain.forEach((target) => this.closeLayer(target));
    if (restoreFocus) this.restoreFocusFor(chain[chain.length - 1]);
    return true;
  }

  private closeLayer(layer: LayerState) {
    if (!layer.shown) return;
    layer.instance._sessionSilent = true;
    try {
      layer.nativeHide!();
    } finally {
      layer.instance._sessionSilent = false;
    }
    this.onHidden(layer);
  }

  private forceClose(layer: LayerState) {
    if (!layer.shown && !layerIsOpen(layer)) {
      this.onHidden(layer);
      return;
    }
    layer.shown = true;
    layer.instance._sessionSilent = true;
    try {
      layer.nativeHide!();
    } finally {
      layer.instance._sessionSilent = false;
    }
    this.onHidden(layer);
  }

  // FOCUS RESTORATION
  // =================
  private restoreFocusFor(anchor: LayerState) {
    const candidates: Array<Element | null | undefined> = [
      anchor.returnFocus,
      anchor.previousActive,
      this.parentFirstFocusable(anchor),
      anchor.doc.body,
    ];
    for (const candidate of candidates) {
      if (candidate && safeFocus(candidate)) return;
    }
  }

  private parentFirstFocusable(layer: LayerState): HTMLElement | null {
    const parent = layer.parent;
    if (!parent || !parent.shown) return null;
    const [first] = focusCandidates(parent.popup);
    return first || null;
  }

  // KEYBOARD ROUTING
  // ================
  private attachKeyHandler(doc: Document) {
    if (this.keyHandlers.has(doc)) return;
    const handler = (event: KeyboardEvent) => this.handleKeyEvent(doc, event);
    this.keyHandlers.set(doc, handler);
    addListener(doc, "compositionstart", this.compositionStart);
    addListener(doc, "compositionend", this.compositionEnd);
    addListener(doc, keydownEvent, handler);
  }

  private detachKeyHandler(doc: Document) {
    const handler = this.keyHandlers.get(doc);
    if (!handler) return;
    removeListener(doc, keydownEvent, handler);
    removeListener(doc, "compositionstart", this.compositionStart);
    removeListener(doc, "compositionend", this.compositionEnd);
    this.keyHandlers.delete(doc);
  }

  private compositionStart = (event: Event) => {
    if (this.compositionNode) return;
    const target = event.target;
    if (isNode(target)) this.compositionNode = target;
  };

  private compositionEnd = (event: Event) => {
    // identity comparison also matches a node adopted into another document
    if (this.compositionNode && event.target === this.compositionNode) {
      this.compositionNode = null;
    }
  };

  private releaseCompositionIfInside(popup: HTMLElement) {
    const node = this.compositionNode;
    if (node && popup.contains(node)) this.compositionNode = null;
  }

  private compositionLocked(): boolean {
    return !!this.compositionNode && this.compositionNode.isConnected;
  }

  private handleKeyEvent(doc: Document, event: KeyboardEvent) {
    // a key event is received only in the document that produced it, and
    // only the document owning the current layer may drive anything
    const top = this.currentLayer();
    if (!top || top.doc !== doc) return;
    if (
      event.isComposing === true ||
      (event as KeyboardEvent & { keyCode?: number }).keyCode === 229
    ) {
      return;
    }
    if (this.compositionLocked()) return;

    const { code } = event;
    if (code === keyEscape) {
      if (
        isModal(top.instance) &&
        top.instance.options?.keyboard === false
      ) {
        // mirrors the native Modal `keyboard: false` option
        return;
      }
      event.preventDefault();
      this.handleEscape(top);
    } else if (code === keyTab) {
      this.handleTab(top, event);
    } else if (code === keyArrowDown || code === keyArrowUp) {
      this.handleArrow(top, event);
    }
  }

  private handleEscape(top: LayerState) {
    if (isDropdown(top.instance)) {
      // first Escape closes the dropdown and gives focus back to its button;
      // a further Escape is needed before the parent layer is considered
      const closed = this.requestSubtreeHide(top, false);
      if (closed) safeFocus(top.instance.element);
      return;
    }
    this.requestSubtreeHide(top, true);
  }

  private handleTab(layer: LayerState, event: KeyboardEvent) {
    const candidates = focusCandidates(layer.popup);
    event.preventDefault();
    if (!candidates.length) {
      // no candidate: keep the cycle anchored on the layer container
      safeFocus(layer.popup);
      return;
    }
    const doc = layer.doc;
    const current = doc.activeElement;
    const first = candidates[0];
    const last = candidates[candidates.length - 1];
    const idx = current ? candidates.indexOf(current as HTMLElement) : -1;
    if (event.shiftKey) {
      safeFocus(idx <= 0 ? last : candidates[idx - 1]);
    } else {
      safeFocus(
        idx === -1 || idx === candidates.length - 1
          ? first
          : candidates[idx + 1],
      );
    }
  }

  private handleArrow(layer: LayerState, event: KeyboardEvent) {
    if (!isDropdown(layer.instance)) return;
    const menu = layer.instance.menu;
    if (!menu) return;
    const items = focusCandidates(menu);
    if (!items.length) return;
    event.preventDefault();
    const doc = layer.doc;
    const current = doc.activeElement;
    const idx = current ? items.indexOf(current as HTMLElement) : -1;
    let next: number;
    if (idx === -1) next = 0;
    else if (event.code === keyArrowDown) {
      next = idx >= items.length - 1 ? items.length - 1 : idx + 1;
    } else {
      next = idx <= 0 ? 0 : idx - 1;
    }
    safeFocus(items[next]);
  }

  private currentLayer(): LayerState | null {
    let current: LayerState | null = null;
    this.layers.forEach((layer) => {
      if (!layer.shown) return;
      if (!current || layer.order > current.order) current = layer;
    });
    return current;
  }

  // DOCUMENT SCOPED OVERLAY / SCROLL LOCK
  // =====================================
  private ensureDoc(doc: Document): DocState {
    let state = this.docs.get(doc);
    if (state) return state;
    const body = getDocumentBody(doc);
    state = {
      bodyStyles: {
        overflow: body.style.overflow,
        paddingRight: body.style.paddingRight,
      },
      backdrop: null,
      locked: false,
    };
    this.docs.set(doc, state);
    return state;
  }

  private applyScrollLock(doc: Document) {
    const state = this.ensureDoc(doc);
    if (state.locked) return;
    const body = getDocumentBody(doc);
    setScrollbar(body, true);
    state.locked = true;
    if (this.hasModalLayer(doc)) {
      this.ensureBackdrop(doc, state);
    }
  }

  private rebalanceDocument(doc: Document) {
    if (this.docHasOpenLayers(doc)) {
      this.ensureDoc(doc);
      this.attachKeyHandler(doc);
      this.applyScrollLock(doc);
      return;
    }
    this.detachKeyHandler(doc);
    const state = this.docs.get(doc);
    if (state) this.releaseDocument(doc, state);
  }

  private releaseDocument(doc: Document, state: DocState) {
    if (this.docHasOpenLayers(doc)) return;
    if (state.backdrop && state.backdrop.parentNode) {
      state.backdrop.parentNode.removeChild(state.backdrop);
    }
    state.backdrop = null;
    state.locked = false;
    const body = getDocumentBody(doc);
    // resetScrollbar also restores fixed / sticky items touched by
    // setScrollbar; then re-apply the exact pre-session body styles
    resetScrollbar(body);
    if (state.bodyStyles) {
      body.style.overflow = state.bodyStyles.overflow;
      body.style.paddingRight = state.bodyStyles.paddingRight;
    }
    this.docs.delete(doc);
  }

  private ensureBackdrop(doc: Document, state: DocState) {
    if (state.backdrop) return;
    const backdrop = doc.createElement("div");
    backdrop.className = "modal-backdrop fade show popup-session-backdrop";
    getDocumentBody(doc).appendChild(backdrop);
    state.backdrop = backdrop;
  }

  private docOpenCount(doc: Document): number {
    let count = 0;
    this.layers.forEach((layer) => {
      if (layer.shown && layer.doc === doc) count += 1;
    });
    return count;
  }

  private docHasOpenLayers(doc: Document): boolean {
    return this.docOpenCount(doc) > 0;
  }

  private hasModalLayer(doc: Document): boolean {
    let found = false;
    this.layers.forEach((layer) => {
      if (layer.shown && layer.doc === doc && isModal(layer.instance)) {
        found = true;
      }
    });
    return found;
  }

  // TREE MAINTENANCE
  // ================
  private requireLayer(instance: SessionComponent): LayerState {
    const layer = this.layers.get(instance);
    if (!layer) {
      throw Error(
        "PopupSession: parent instance is not attached to this session",
      );
    }
    return layer;
  }

  private forEachDescendant(
    layer: LayerState,
    cb: (child: LayerState) => void,
  ) {
    layer.children.forEach((child) => {
      this.forEachDescendant(child, cb);
      cb(child);
    });
  }

  private unlinkLayer(layer: LayerState) {
    if (layer.parent) layer.parent.children.delete(layer);
    else this.roots.delete(layer);
    layer.children.forEach((child) => {
      child.parent = layer.parent;
      if (layer.parent) layer.parent.children.add(child);
      else this.roots.add(child);
    });
    this.layers.delete(layer.instance);
    registry.delete(layer.instance);
  }

  private detachLayer(layer: LayerState) {
    this.restoreNative(layer);
    if (layer.parent) layer.parent.children.delete(layer);
    else this.roots.delete(layer);
    this.layers.delete(layer.instance);
    registry.delete(layer.instance);
  }

  private restoreNative(layer: LayerState) {
    const { instance } = layer;
    if (layer.nativeShow) {
      instance.show = layer.nativeShow as typeof instance.show;
    }
    if (layer.nativeHide) {
      instance.hide = layer.nativeHide as typeof instance.hide;
    }
    if (layer.nativeDispose) {
      instance.dispose = layer.nativeDispose as typeof instance.dispose;
    }
    layer.nativeShow = layer.nativeHide = layer.nativeDispose = null;
  }
}

export { registry as sessionRegistry };
