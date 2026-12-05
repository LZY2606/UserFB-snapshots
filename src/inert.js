/**
 * This work is licensed under the W3C Software and Document License
 * (http://www.w3.org/Consortium/Legal/2015/copyright-software-and-document).
 */

(function() {
  // Return early if we're not running inside of the browser.
  if (typeof window === 'undefined' || typeof Element === 'undefined') {
    return;
  }

  // Convenience function for converting NodeLists.
  /** @type {typeof Array.prototype.slice} */
  const slice = Array.prototype.slice;

  /**
   * IE has a non-standard name for "matches".
   * @type {typeof Element.prototype.matches}
   */
  const matches =
      Element.prototype.matches || Element.prototype.msMatchesSelector;

  /** @type {string} */
  const _focusableElementsString = ['a[href]',
                                    'area[href]',
                                    'input:not([disabled])',
                                    'select:not([disabled])',
                                    'textarea:not([disabled])',
                                    'button:not([disabled])',
                                    'details',
                                    'summary',
                                    'iframe',
                                    'object',
                                    'embed',
                                    'video',
                                    '[contenteditable]'].join(',');

  /** @type {?InertManager} The singleton manager, set once it exists. */
  let _activeManager = null;

  // Native attribute mutators, captured before the interception wrappers are
  // installed. The polyfill's own mediated writes go through these references
  // so they are never mistaken for author intent.
  /** @type {typeof Element.prototype.setAttribute} */
  const nativeSetAttribute = Element.prototype.setAttribute;
  /** @type {typeof Element.prototype.removeAttribute} */
  const nativeRemoveAttribute = Element.prototype.removeAttribute;

  /**
   * Perform an attribute write on behalf of the polyfill. Bypasses the author
   * interception wrappers via the saved native mutators, so mediated writes
   * never update recorded author intent. Test DOMs can bracket the write via
   * the global hooks for queue introspection.
   * @param {!Element} element
   * @param {string} name
   * @param {?string} value A string sets the attribute; null removes it.
   */
  /**
   * The last value written by the polyfill per element/attribute (null means a
   * mediated removal). The mutation observer uses this as a fallback to detect
   * author writes performed through channels that bypass the instance-level
   * setAttribute interception (e.g. reflected IDL setters such as
   * `element.tabIndex = x`, setAttributeNS or setAttributeNode). Entries are
   * retained across observers rather than consumed by the first one.
   * @type {!WeakMap<!Element, !Map<string, ?string>>}
   */
  const _selfWrites = new WeakMap();

  function writeAttribute(element, name, value) {
    // Idempotent: re-applying the same mediated value must not queue
    // redundant mutation records or re-trigger observers.
    const current = element.hasAttribute(name) ?
        element.getAttribute(name) : null;
    if (current === value) {
      return;
    }
    let journal = _selfWrites.get(element);
    if (!journal) {
      journal = new Map();
      _selfWrites.set(element, journal);
    }
    journal.set(name, value);
    const begin = window.__inertDomWriteBegin;
    if (begin) {
      begin(element, name, value);
    }
    try {
      if (value === null) {
        nativeRemoveAttribute.call(element, name);
      } else {
        nativeSetAttribute.call(element, name, value);
      }
    } finally {
      const end = window.__inertDomWriteEnd;
      if (end) {
        end(element, name, value);
      }
    }
  }

  /**
   * Fallback classification used by the mutation observer when an attribute
   * record was not already handled by the synchronous interception wrappers.
   * A record whose current DOM value still matches the polyfill's last mediated
   * write is self-generated; anything else is an author write that bypassed
   * the wrappers.
   * @param {!Element} element
   * @param {string} name
   * @return {boolean}
   */
  function isMediatedAttributeValue(element, name) {
    const journal = _selfWrites.get(element);
    if (!journal || !journal.has(name)) {
      return false;
    }
    const actual = element.hasAttribute(name) ?
        element.getAttribute(name) : null;
    return journal.get(name) === actual;
  }

  /**
   * Elements currently backed by an InertNode. The interception wrappers use
   * it to route author tabindex writes to intent capture instead of the DOM.
   * @type {!WeakMap<!Element, !InertNode>}
   */
  const _managedElements = new WeakMap();

  /**
   * Elements that are themselves inert roots, mapped to their InertRoot, so
   * author aria-hidden writes can be captured synchronously.
   * @type {!WeakMap<!Element, !InertRoot>}
   */
  const _inertRootElements = new WeakMap();

  /** Elements whose native mutators have already been wrapped. */
  const _wrappedElements = new WeakSet();

  /**
   * Wrap an element's attribute mutators once. Author calls are routed to the
   * active InertNode/InertRoot for synchronous intent capture; the polyfill's
   * own writes use the saved native mutators via `writeAttribute` and so pass
   * through untouched. When the element is not managed the wrappers are plain
   * pass-throughs.
   * @param {!Element} element
   */
  function installAttributeInterceptors(element) {
    if (_wrappedElements.has(element)) {
      return;
    }
    _wrappedElements.add(element);
    element.setAttribute = function(name, value) {
      const attrName = String(name).toLowerCase();
      const inertNode = _managedElements.get(this);
      const inertRoot = _inertRootElements.get(this);
      if (inertNode && attrName === 'tabindex') {
        inertNode.authorSetTabIndex(String(value));
        return;
      }
      if (inertRoot && attrName === 'aria-hidden') {
        inertRoot.noteAuthorAriaHidden(String(value));
        return;
      }
      // A tabindex appearing on a wrapped but not-yet-managed element may
      // make it focusable inside an inert subtree; adopt it synchronously so
      // it can never be transiently focusable before the mutation observer
      // runs. Elements that never had interceptors installed are handled by
      // the observer instead.
      if (attrName === 'tabindex' && _activeManager) {
        nativeSetAttribute.call(this, name, value);
        if (_activeManager.adoptNewlyFocusable(this)) {
          return;
        }
      } else {
        nativeSetAttribute.call(this, name, value);
      }
    };
    element.removeAttribute = function(name) {
      const attrName = String(name).toLowerCase();
      const inertNode = _managedElements.get(this);
      const inertRoot = _inertRootElements.get(this);
      if (inertNode && attrName === 'tabindex') {
        inertNode.authorSetTabIndex(null);
        return;
      }
      if (inertRoot && attrName === 'aria-hidden') {
        inertRoot.noteAuthorAriaHidden(null);
        return;
      }
      nativeRemoveAttribute.call(this, name);
    };
  }

  /**
   * `InertRoot` manages a single inert subtree, i.e. a DOM subtree whose root element has an `inert`
   * attribute.
   *
   * Its main functions are:
   *
   * - to create and maintain a set of managed `InertNode`s, including when mutations occur in the
   *   subtree. The `makeSubtreeUnfocusable()` method handles collecting `InertNode`s via registering
   *   each focusable node in the subtree with the singleton `InertManager` which manages all known
   *   focusable nodes within inert subtrees. `InertManager` ensures that a single `InertNode`
   *   instance exists for each focusable node which has at least one inert root as an ancestor.
   *
   * - to notify all managed `InertNode`s when this subtree stops being inert (i.e. when the `inert`
   *   attribute is removed from the root node). This is handled in the destructor, which calls the
   *   `deregister` method on `InertManager` for each managed inert node.
   *
   * Attribute values written by the author while the subtree is inert are tracked as the author's
   * intended state; restoring on destruction reinstates that intent rather than a stale snapshot
   * taken when the subtree became inert.
   */
  class InertRoot {
    /**
     * @param {!HTMLElement} rootElement The HTMLElement at the root of the inert subtree.
     * @param {!InertManager} inertManager The global singleton InertManager object.
     */
    constructor(rootElement, inertManager) {
      /** @type {!InertManager} */
      this._inertManager = inertManager;

      /** @type {!HTMLElement} */
      this._rootElement = rootElement;

      /**
       * @type {!Set<!InertNode>}
       * All managed focusable nodes in this InertRoot's subtree.
       */
      this._managedNodes = new Set();

      /**
       * Every node (light root, open shadow roots) observed by `this._observer`.
       * @type {!Set<!Node>}
       */
      this._observedTargets = new Set();

      /**
       * The latest assigned-node set seen per slotted element, so slotchange
       * can reconcile ownership without reviving already-restored state.
       * @type {!Map<!HTMLSlotElement, !Set<!Node>>}
       */
      this._slotAssignments = new Map();

      /**
       * True while `destructor()` is unwinding this root; distinguishes a real
       * teardown from a transient childList removal that is re-added in the
       * same mutation batch.
       * @type {boolean}
       */
      this._destroying = false;

      // Watch for:
      // - any additions in the subtree: make them unfocusable too
      // - any removals from the subtree: remove them from this inert root's managed nodes
      // - attribute changes: if `tabindex` is added, or removed from an intrinsically focusable
      //   element, make that node a managed node.
      // The observer must exist before the subtree walk, which may adopt open
      // shadow roots and start observing them immediately.
      this._onMutation = this._onMutation.bind(this);
      this._onSlotChange = this._onSlotChange.bind(this);
      this._observer = new MutationObserver(this._onMutation);
      this._startObserving(this._rootElement);

      // Capture author aria-hidden writes synchronously; mediated writes use
      // the native mutators and bypass this interception.
      installAttributeInterceptors(rootElement);
      _inertRootElements.set(rootElement, this);

      // Make the subtree hidden from assistive technology, remembering the
      // author's current aria-hidden value (null means the attribute is absent).
      /** @type {?string} */
      this._savedAriaHidden = rootElement.hasAttribute('aria-hidden') ?
          rootElement.getAttribute('aria-hidden') : null;
      writeAttribute(rootElement, 'aria-hidden', 'true');

      // Make all focusable elements in the subtree unfocusable and add them to _managedNodes
      this._makeSubtreeUnfocusable(this._rootElement);
    }

    /**
     * Synchronously invoked from the setAttribute/removeAttribute interceptor
     * when the author changes aria-hidden on this inert root. Records the
     * author's intent and keeps the subtree hidden while inert.
     * @param {?string} value The author's new value, or null for removal.
     */
    noteAuthorAriaHidden(value) {
      this._savedAriaHidden = value;
      if (this._rootElement.getAttribute('aria-hidden') !== 'true') {
        writeAttribute(this._rootElement, 'aria-hidden', 'true');
      }
    }

    /**
     * Call this whenever this object is about to become obsolete.  This unwinds all of the state
     * stored in this object and updates the state of all of the managed nodes.
     */
    destructor() {
      this._destroying = true;
      this._observer.disconnect();
      this._observedTargets.forEach((target) => {
        if (target.removeEventListener) {
          target.removeEventListener('slotchange', this._onSlotChange);
        }
      });

      if (this._rootElement) {
        // Stop intercepting before the mediated restore so the native value is
        // written back, then restore the author's last-known aria-hidden
        // intent, which may have changed while the subtree was inert.
        _inertRootElements.delete(this._rootElement);
        writeAttribute(this._rootElement, 'aria-hidden', this._savedAriaHidden);
      }

      this._managedNodes.forEach(function(inertNode) {
        this._unmanageNode(inertNode.node);
      }, this);

      // Note we cast the nulls to the ANY type here because:
      // 1) We want the class properties to be declared as non-null, or else we
      //    need even more casts throughout this code. All bets are off if an
      //    instance has been destroyed and a method is called.
      // 2) We don't want to cast "this", because we want type-aware optimizations
      //    to know which properties we're setting.
      this._observer = /** @type {?} */ (null);
      this._rootElement = /** @type {?} */ (null);
      this._managedNodes = /** @type {?} */ (null);
      this._observedTargets = /** @type {?} */ (null);
      this._slotAssignments = /** @type {?} */ (null);
      this._inertManager = /** @type {?} */ (null);
    }

    /**
     * @return {!Set<!InertNode>} A copy of this InertRoot's managed nodes set.
     */
    get managedNodes() {
      return new Set(this._managedNodes);
    }

    /** @return {boolean} */
    get hasSavedAriaHidden() {
      return this._savedAriaHidden !== null;
    }

    /** @param {?string} ariaHidden */
    set savedAriaHidden(ariaHidden) {
      this._savedAriaHidden = ariaHidden;
    }

    /** @return {?string} */
    get savedAriaHidden() {
      return this._savedAriaHidden;
    }

    /**
     * Observe `target` (and its subtree) for mutations and slot reassignment.
     * @param {!Node} target
     */
    _startObserving(target) {
      if (this._observedTargets.has(target)) {
        return;
      }
      this._observedTargets.add(target);
      this._observer.observe(target, {attributes: true, childList: true, subtree: true});
      // Minimal stub DOMs used by the offline baseline may omit EventTarget.
      if (target.addEventListener) {
        target.addEventListener('slotchange', this._onSlotChange);
      }
    }

    /**
     * An open shadow root has appeared inside the subtree; its trees are part
     * of the composed subtree and need the same treatment as the light tree.
     * @param {!ShadowRoot} shadowRoot
     */
    _adoptShadowRoot(shadowRoot) {
      this._startObserving(shadowRoot);
      this._makeSubtreeUnfocusable(shadowRoot);
    }

    /**
     * @param {!Node} startNode
     */
    _makeSubtreeUnfocusable(startNode) {
      composedTreeWalk(startNode, (node) => this._visitNode(node));

      let activeElement = document.activeElement;

      if (!document.body.contains(startNode)) {
        // startNode may be in shadow DOM, so find its nearest shadowRoot to get the activeElement.
        let node = startNode;
        /** @type {!ShadowRoot|undefined} */
        let root = undefined;
        while (node) {
          if (node.nodeType === Node.DOCUMENT_FRAGMENT_NODE) {
            root = /** @type {!ShadowRoot} */ (node);
            break;
          }
          node = node.parentNode;
        }
        if (root) {
          activeElement = root.activeElement;
        }
      }
      if (startNode.contains(activeElement)) {
        activeElement.blur();
        // In IE11, if an element is already focused, and then set to tabindex=-1
        // calling blur() will not actually move the focus.
        // To work around this we call focus() on the body instead.
        if (activeElement === document.activeElement) {
          document.body.focus();
        }
      }
    }

    /**
     * @param {!Node} node
     */
    _visitNode(node) {
      if (node.nodeType !== Node.ELEMENT_NODE) {
        return;
      }
      const element = /** @type {!HTMLElement} */ (node);

      // If a descendant inert root becomes un-inert, its descendants will still be inert because of
      // this inert root, so all of its managed nodes need to be adopted by this InertRoot.
      if (element !== this._rootElement && element.hasAttribute('inert')) {
        this._adoptInertRoot(element);
      }

      // Open shadow roots are part of the composed subtree; observe them so
      // later moves across the shadow boundary are reconciled.
      if (element.shadowRoot) {
        this._adoptShadowRoot(element.shadowRoot);
      }

      if (matches.call(element, _focusableElementsString) || element.hasAttribute('tabindex')) {
        this._manageNode(element);
      }

      // Remember the nodes currently rendered by each slot so slotchange can
      // diff against the new assignment later.
      if (element.localName === 'slot' && element.assignedNodes) {
        const assigned = slice.call(element.assignedNodes({flatten: true}));
        this._slotAssignments.set(element, new Set(assigned));
      }
    }

    /**
     * Register the given node with this InertRoot and with InertManager.
     * @param {!Node} node
     */
    _manageNode(node) {
      const inertNode = this._inertManager.register(node, this);
      this._managedNodes.add(inertNode);
    }

    /**
     * Unregister the given node with this InertRoot and with InertManager.
     * @param {!Node} node
     */
    _unmanageNode(node) {
      const inertNode = this._inertManager.deregister(node, this);
      if (inertNode) {
        this._managedNodes.delete(inertNode);
      }
    }

    /**
     * Unregister the entire subtree starting at `startNode`.
     * @param {!Node} startNode
     */
    _unmanageSubtree(startNode) {
      composedTreeWalk(startNode, (node) => this._unmanageNode(node));
    }

    /**
     * If a descendant node is found with an `inert` attribute, adopt its managed nodes.
     * @param {!HTMLElement} node
     */
    _adoptInertRoot(node) {
      let inertSubroot = this._inertManager.getInertRoot(node);

      // During initialisation this inert root may not have been registered yet,
      // so register it now if need be.
      if (!inertSubroot) {
        this._inertManager.setInert(node, true);
        inertSubroot = this._inertManager.getInertRoot(node);
      }

      inertSubroot.managedNodes.forEach(function(savedInertNode) {
        this._manageNode(savedInertNode.node);
      }, this);
    }

    /**
     * Reconcile managed ownership after a `<slot>` is re-assigned. Nodes that
     * leave the slot are released by this root first; nodes that enter it are
     * adopted, so the root that still contains the node keeps enforcing state
     * and only the final owner performs the restore.
     * @param {!Event} event
     */
    _onSlotChange(event) {
      const slot = /** @type {!HTMLSlotElement} */ (event.target);
      if (!slot || slot.localName !== 'slot' || !slot.assignedNodes) {
        return;
      }
      const now = new Set(slice.call(slot.assignedNodes({flatten: true})));
      const before = this._slotAssignments.get(slot) || new Set();
      before.forEach((node) => {
        if (!now.has(node)) {
          this._unmanageSubtree(node);
        }
      });
      now.forEach((node) => {
        if (!before.has(node)) {
          this._makeSubtreeUnfocusable(node);
        }
      });
      this._slotAssignments.set(slot, now);
    }

    /**
     * Deliver any mutations queued for this root but not yet dispatched.
     * Called before destruction so author attribute writes that arrived in
     * the same batch as the release are captured as intent first, instead of
     * being discarded with the still-connected observer's pending records.
     */
    _flushPendingMutations() {
      if (!this._observer || !this._observer.takeRecords) {
        return;
      }
      const records = this._observer.takeRecords();
      if (records.length) {
        this._onMutation(records, this._observer);
      }
    }

    /**
     * Callback used when mutation observer detects subtree additions, removals, or attribute changes.
     * @param {!Array<!MutationRecord>} records
     * @param {!MutationObserver} self
     */
    _onMutation(records, self) {
      const childListRecords = [];
      const attributeRecords = [];
      records.forEach(function(record) {
        // Test realms mark records generated by a mediated write. In a real
        // browser these records are simply no-ops thanks to the idempotent
        // guards below and the interception wrappers.
        if (record.__inertMuted) {
          return;
        }
        if (record.type === 'childList') {
          childListRecords.push(record);
        } else if (record.type === 'attributes') {
          attributeRecords.push(record);
        }
      });

      // Phase 1: adopt everything entering the subtree and process structural
      // attribute changes, so ownership is gained before it is released.
      childListRecords.forEach(function(record) {
        slice.call(record.addedNodes).forEach(function(node) {
          this._makeSubtreeUnfocusable(node);
        }, this);
      }, this);
      attributeRecords.forEach(function(record) {
        this._onAttributeMutation(record);
      }, this);

      // Phase 2: release everything that left the subtree. A node moved
      // straight from one inert root to another is still managed by its new
      // owner at this point, so it is not restored prematurely.
      childListRecords.forEach(function(record) {
        slice.call(record.removedNodes).forEach(function(node) {
          this._unmanageSubtree(node);
        }, this);
      }, this);
    }

    /**
     * Handle a single author-driven attribute mutation. Author intent for
     * tabindex/aria-hidden on managed nodes is normally captured synchronously
     * by the interception wrappers; the observer is the fallback for writes
     * that bypass those wrappers (reflected IDL setters, setAttributeNS),
     * plus structural concerns: an element the author just made focusable and
     * newly added inert roots.
     * @param {!MutationRecord} record
     */
    _onAttributeMutation(record) {
      const target = /** @type {!HTMLElement} */ (record.target);
      if (record.attributeName === 'tabindex') {
        const inertNode = this._inertManager.getInertNode(target);
        if (inertNode) {
          // A value still matching the library's last mediated write is the
          // library's own record. Anything else is an author bypass write.
          if (isMediatedAttributeValue(target, 'tabindex')) {
            return;
          }
          const authorValue = target.hasAttribute('tabindex') ?
              target.getAttribute('tabindex') : null;
          inertNode.authorSetTabIndex(authorValue);
          return;
        }
        if (target.hasAttribute('tabindex')) {
          // A previously non-focusable node was made focusable by the author.
          this._manageNode(target);
        }
      } else if (target === this._rootElement &&
                 record.attributeName === 'aria-hidden') {
        if (isMediatedAttributeValue(target, 'aria-hidden')) {
          return;
        }
        const authorValue = target.hasAttribute('aria-hidden') ?
            target.getAttribute('aria-hidden') : null;
        this.noteAuthorAriaHidden(authorValue);
      } else if (target !== this._rootElement &&
                 record.attributeName === 'inert' &&
                 target.hasAttribute('inert')) {
        // If a new inert root is added, adopt its managed nodes and make sure it knows about the
        // already managed nodes from this inert subroot.
        this._adoptInertRoot(target);
        const inertSubroot = this._inertManager.getInertRoot(target);
        this._managedNodes.forEach(function(managedNode) {
          if (target.contains(managedNode.node)) {
            inertSubroot._manageNode(managedNode.node);
          }
        });
      }
    }
  }

  /**
   * `InertNode` initialises and manages a single inert node.
   * A node is inert if it is a descendant of one or more inert root elements.
   *
   * On construction, `InertNode` records the author's current `tabindex` value for the node, if any,
   * and either removes the `tabindex` attribute or sets it to `-1`, depending on whether the
   * element is intrinsically focusable or not.
   *
   * Author edits to `tabindex` while the node is managed update the recorded intent instead of
   * being clobbered, so destruction restores the author's latest value (or absence), never a stale
   * snapshot.
   *
   * `InertNode` maintains a set of `InertRoot`s which are descendants of this `InertNode`. When an
   * `InertRoot` is destroyed, and calls `InertManager.deregister()`, the `InertManager` notifies the
   * `InertNode` via `removeInertRoot()`, which in turn destroys the `InertNode` if no `InertRoot`s
   * remain in the set.
   */
  class InertNode {
    /**
     * @param {!Node} node A focusable element to be made inert.
     * @param {!InertRoot} inertRoot The inert root element associated with this inert node.
     */
    constructor(node, inertRoot) {
      /** @type {!Node} */
      this._node = node;

      /** @type {boolean} */
      this._overrodeFocusMethod = false;

      /**
       * @type {!Set<!InertRoot>} The set of descendant inert roots.
       *    If and only if this set becomes empty, this node is no longer inert.
       */
      this._inertRoots = new Set([inertRoot]);

      /**
       * The author's latest tabindex intent: null means the attribute is absent.
       * @type {?string}
       */
      this._savedTabIndex = node.hasAttribute('tabindex') ?
          node.getAttribute('tabindex') : null;

      /** @type {boolean} */
      this._destroyed = false;

      // Route every subsequent author attribute call through intent capture.
      installAttributeInterceptors(node);
      _managedElements.set(node, this);

      // Save any prior tabindex info and make this node untabbable
      this.ensureUntabbable();
    }

    /**
     * Call this whenever this object is about to become obsolete.
     * This makes the managed node focusable again and deletes all of the previously stored state.
     */
    destructor() {
      this._throwIfDestroyed();

      if (this._node && this._node.nodeType === Node.ELEMENT_NODE) {
        const element = /** @type {!HTMLElement} */ (this._node);
        // Stop intercepting before the mediated restore, then restore the
        // author's last-known tabindex intent; null removes the attribute
        // rather than reinstating an obsolete snapshot.
        _managedElements.delete(element);
        writeAttribute(element, 'tabindex', this._savedTabIndex);

        // Use `delete` to restore native focus method.
        if (this._overrodeFocusMethod) {
          delete element.focus;
        }
      }

      // See note in InertRoot.destructor for why we cast these nulls to ANY.
      this._node = /** @type {?} */ (null);
      this._inertRoots = /** @type {?} */ (null);
      this._destroyed = true;
    }

    /**
     * @type {boolean} Whether this object is obsolete because the managed node is no longer inert.
     * If the object has been destroyed, any attempt to access it will cause an exception.
     */
    get destroyed() {
      return /** @type {!InertNode} */ (this)._destroyed;
    }

    /**
     * Throw if user tries to access destroyed InertNode.
     */
    _throwIfDestroyed() {
      if (this.destroyed) {
        throw new Error('Trying to access destroyed InertNode');
      }
    }

    /** @return {boolean} */
    get hasSavedTabIndex() {
      return this._savedTabIndex !== null;
    }

    /** @return {!Node} */
    get node() {
      this._throwIfDestroyed();
      return this._node;
    }

    /** @param {?string} tabIndex */
    set savedTabIndex(tabIndex) {
      this._throwIfDestroyed();
      this._savedTabIndex = tabIndex;
    }

    /** @return {?string} */
    get savedTabIndex() {
      this._throwIfDestroyed();
      return this._savedTabIndex;
    }

    /**
     * Synchronously invoked from the setAttribute/removeAttribute interceptor
     * when the author changes tabindex while the node is managed. Records the
     * author's intent and immediately re-applies the inert state, so no author
     * value can transiently make the node focusable.
     * @param {?string} value The author's new value, or null for removal.
     */
    authorSetTabIndex(value) {
      this._throwIfDestroyed();
      this._savedTabIndex = value;
      this.ensureUntabbable();
    }

    /**
     * Make the node untabbable and unfocusable while keeping the author's
     * intent recorded. Idempotent: mediated re-application (e.g. ownership
     * transfer) does not queue redundant mutation records.
     */
    ensureUntabbable() {
      if (this.node.nodeType !== Node.ELEMENT_NODE) {
        return;
      }
      const element = /** @type {!HTMLElement} */ (this.node);
      if (matches.call(element, _focusableElementsString)) {
        if (element.getAttribute('tabindex') !== '-1') {
          writeAttribute(element, 'tabindex', '-1');
        }
        if (element.nodeType === Node.ELEMENT_NODE && !this._overrodeFocusMethod) {
          element.focus = function() {};
          this._overrodeFocusMethod = true;
        }
      } else if (element.hasAttribute('tabindex')) {
        // A non-intrinsically-focusable element was only focusable because of
        // the author's tabindex; removing it makes it unfocusable while inert.
        writeAttribute(element, 'tabindex', null);
      }
    }

    /**
     * Add another inert root to this inert node's set of managing inert roots.
     * @param {!InertRoot} inertRoot
     */
    addInertRoot(inertRoot) {
      this._throwIfDestroyed();
      this._inertRoots.add(inertRoot);
    }

    /**
     * Remove the given inert root from this inert node's set of managing inert roots.
     * If the set of managing inert roots becomes empty, this node is no longer inert,
     * so the object should be destroyed.
     * @param {!InertRoot} inertRoot
     */
    removeInertRoot(inertRoot) {
      this._throwIfDestroyed();
      this._inertRoots.delete(inertRoot);
      if (this._inertRoots.size === 0) {
        this.destructor();
      }
    }
  }

  /**
   * InertManager is a per-document singleton object which manages all inert roots and nodes.
   *
   * When an element becomes an inert root by having an `inert` attribute set and/or its `inert`
   * property set to `true`, the `setInert` method creates an `InertRoot` object for the element.
   * The `InertRoot` in turn registers itself as managing all of the element's focusable descendant
   * nodes via the `register()` method. The `InertManager` ensures that a single `InertNode`
   * instance is created for each such node, via the `_managedNodes` map.
   */
  class InertManager {
    /**
     * @param {!Document} document
     */
    constructor(document) {
      if (!document) {
        throw new Error('Missing required argument; InertManager needs to wrap a document.');
      }

      /** @type {!Document} */
      this._document = document;

      /**
       * All managed nodes known to this InertManager. In a map to allow looking up by Node.
       * @type {!Map<!Node, !InertNode>}
       */
      this._managedNodes = new Map();

      /**
       * All inert roots known to this InertManager. In a map to allow looking up by Node.
       * @type {!Map<!Node, !InertRoot>}
       */
      this._inertRoots = new Map();

      /**
       * Observer for mutations on `document.body`.
       * @type {!MutationObserver}
       */
      this._observer = new MutationObserver(this._watchForInert.bind(this));

      // Add inert style.
      addInertStyle(document.head || document.body || document.documentElement);

      // Wait for document to be loaded.
      if (document.readyState === 'loading') {
        document.addEventListener('DOMContentLoaded', this._onDocumentLoaded.bind(this));
      } else {
        this._onDocumentLoaded();
      }
    }

    /**
     * Set whether the given element should be an inert root or not.
     * @param {!HTMLElement} root
     * @param {boolean} inert
     */
    setInert(root, inert) {
      if (inert) {
        if (this._inertRoots.has(root)) { // element is already inert
          return;
        }

        const inertRoot = new InertRoot(root, this);
        this._inertRoots.set(root, inertRoot);
        root.setAttribute('inert', '');
        // If not contained in the document, it must be in a shadowRoot.
        // Ensure inert styles are added there.
        if (!this._document.body.contains(root)) {
          let parent = root.parentNode;
          while (parent) {
            if (parent.nodeType === 11) {
              addInertStyle(parent);
            }
            parent = parent.parentNode;
          }
        }
      } else {
        if (!this._inertRoots.has(root)) { // element is already non-inert
          return;
        }

        const inertRoot = this._inertRoots.get(root);
        // Capture pending author edits before the observer is disconnected;
        // afterwards they would be dropped and stale snapshots restored.
        inertRoot._flushPendingMutations();
        this._inertRoots.delete(root);
        inertRoot.destructor();
        root.removeAttribute('inert');
      }
    }

    /**
     * Get the InertRoot object corresponding to the given inert root element, if any.
     * @param {!Node} element
     * @return {!InertRoot|undefined}
     */
    getInertRoot(element) {
      return this._inertRoots.get(element);
    }

    /**
     * Get the InertNode object corresponding to the given managed element, if any.
     * @param {!Node} element
     * @return {!InertNode|undefined}
     */
    getInertNode(element) {
      return this._managedNodes.get(element);
    }

    /**
     * An element just received a tabindex while inside an inert subtree but is
     * not yet managed. Adopt it under every inert root whose composed subtree
     * contains it, so it is immediately made unfocusable.
     * @param {!Element} element
     * @return {boolean} Whether the element was adopted by at least one root.
     */
    adoptNewlyFocusable(element) {
      if (this._managedNodes.has(element)) {
        return true;
      }
      let adopted = false;
      this._inertRoots.forEach(function(inertRoot, rootElement) {
        if (composedContains(rootElement, element)) {
          inertRoot._manageNode(element);
          adopted = true;
        }
      });
      return adopted;
    }

    /**
     * Register the given InertRoot as managing the given node.
     * In the case where the node has a previously existing inert root, this inert root will
     * be added to its set of inert roots.
     * @param {!Node} node
     * @param {!InertRoot} inertRoot
     * @return {!InertNode} inertNode
     */
    register(node, inertRoot) {
      let inertNode = this._managedNodes.get(node);
      if (inertNode !== undefined) { // node was already in an inert subtree
        inertNode.addInertRoot(inertRoot);
        // The node may have just been adopted (subtree move, slot change) with
        // an author value still on the DOM; the new owner enforces the inert
        // state immediately rather than assuming a previous owner's writes
        // are still in place.
        inertNode.ensureUntabbable();
      } else {
        inertNode = new InertNode(node, inertRoot);
      }

      this._managedNodes.set(node, inertNode);

      return inertNode;
    }

    /**
     * De-register the given InertRoot as managing the given inert node.
     * Removes the inert root from the InertNode's set of managing inert roots, and remove the inert
     * node from the InertManager's set of managed nodes if it is destroyed.
     * If the node is not currently managed, this is essentially a no-op.
     * @param {!Node} node
     * @param {!InertRoot} inertRoot
     * @return {?InertNode} The potentially destroyed InertNode associated with this node, if any.
     */
    deregister(node, inertRoot) {
      const inertNode = this._managedNodes.get(node);
      if (!inertNode) {
        return null;
      }

      // A childList removal can be transient: the node may have been re-added
      // somewhere inside the same subtree in the same mutation batch. If this
      // root is still alive and still contains the node, it keeps ownership.
      if (!inertRoot._destroying &&
          inertNode._inertRoots.has(inertRoot) &&
          composedContains(inertRoot._rootElement, node)) {
        return inertNode;
      }

      // The DOM may already have moved this node into another inert subtree
      // (childList batch, open shadow root or slot reassignment) even if that
      // root's observer has not run yet. Transfer ownership to every surviving
      // root whose composed subtree now contains the node, so the old root
      // never restores attributes the new root is still enforcing.
      this._inertRoots.forEach(function(otherRoot, otherElement) {
        if (otherRoot === inertRoot) {
          return;
        }
        if (composedContains(otherElement, node) &&
            !inertNode._inertRoots.has(otherRoot)) {
          inertNode.addInertRoot(otherRoot);
          otherRoot._managedNodes.add(inertNode);
          // The new owner re-applies the inert state to the transferred node.
          inertNode.ensureUntabbable();
        }
      });

      inertNode.removeInertRoot(inertRoot);
      if (inertNode.destroyed) {
        this._managedNodes.delete(node);
      }

      return inertNode;
    }

    /**
     * An open shadow root was attached to `host`; any inert root whose
     * composed subtree contains the host must start managing the new tree.
     * @param {!HTMLElement} host
     * @param {!ShadowRoot} shadowRoot
     */
    shadowRootAttached(host, shadowRoot) {
      this._inertRoots.forEach(function(inertRoot, rootElement) {
        if (composedContains(rootElement, host)) {
          inertRoot._adoptShadowRoot(shadowRoot);
        }
      });
    }

    /**
     * Callback used when document has finished loading.
     */
    _onDocumentLoaded() {
      // Find all inert roots in document and make them actually inert.
      const inertElements = slice.call(this._document.querySelectorAll('[inert]'));
      inertElements.forEach(function(inertElement) {
        this.setInert(inertElement, true);
      }, this);

      // Comment this out to use programmatic API only.
      this._observer.observe(this._document.body || this._document.documentElement, {attributes: true, subtree: true, childList: true});
    }

    /**
     * Callback used when mutation observer detects attribute changes.
     * @param {!Array<!MutationRecord>} records
     * @param {!MutationObserver} self
     */
    _watchForInert(records, self) {
      const _this = this;
      records.forEach(function(record) {
        if (record.__inertMuted) {
          return;
        }
        switch (record.type) {
        case 'childList':
          slice.call(record.addedNodes).forEach(function(node) {
            if (node.nodeType !== Node.ELEMENT_NODE) {
              return;
            }
            const inertElements = slice.call(node.querySelectorAll('[inert]'));
            if (matches.call(node, '[inert]')) {
              inertElements.unshift(node);
            }
            inertElements.forEach(function(inertElement) {
              this.setInert(inertElement, true);
            }, _this);
          }, _this);
          break;
        case 'attributes':
          if (record.attributeName !== 'inert') {
            return;
          }
          const target = /** @type {!HTMLElement} */ (record.target);
          const inert = target.hasAttribute('inert');
          _this.setInert(target, inert);
          break;
        }
      }, this);
    }
  }

  /**
   * Whether `ancestor` contains `node` in the composed tree, crossing open
   * shadow boundaries via the shadow host chain.
   * @param {!Node} ancestor
   * @param {!Node} node
   * @return {boolean}
   */
  function composedContains(ancestor, node) {
    let current = node;
    while (current) {
      if (current === ancestor) {
        return true;
      }
      if (current.nodeType === Node.DOCUMENT_FRAGMENT_NODE && current.host) {
        current = current.host;
      } else {
        current = current.parentNode;
      }
    }
    return false;
  }

  /**
   * Recursively walk the composed tree from |node|.
   * @param {!Node} node
   * @param {(function (!HTMLElement))=} callback Callback to be called for each element traversed,
   *     before descending into child nodes.
   * @param {?ShadowRoot=} shadowRootAncestor The nearest ShadowRoot ancestor, if any.
   */
  function composedTreeWalk(node, callback, shadowRootAncestor) {
    if (node.nodeType == Node.ELEMENT_NODE) {
      const element = /** @type {!HTMLElement} */ (node);
      if (callback) {
        callback(element);
      }

      // Descend into node:
      // If it has a ShadowRoot, ignore all child elements - these will be picked
      // up by the <content> or <shadow> elements. Descend straight into the
      // ShadowRoot.
      const shadowRoot = /** @type {!HTMLElement} */ (element).shadowRoot;
      if (shadowRoot) {
        composedTreeWalk(shadowRoot, callback, shadowRoot);
        return;
      }

      // If it is a <content> element, descend into distributed elements - these
      // are elements from outside the shadow root which are rendered inside the
      // shadow DOM.
      if (element.localName == 'content') {
        const content = /** @type {!HTMLContentElement} */ (element);
        // Verifies if ShadowDom v0 is supported.
        const distributedNodes = content.getDistributedNodes ?
          content.getDistributedNodes() : [];
        for (let i = 0; i < distributedNodes.length; i++) {
          composedTreeWalk(distributedNodes[i], callback, shadowRootAncestor);
        }
        return;
      }

      // If it is a <slot> element, descend into assigned nodes - these
      // are elements from outside the shadow root which are rendered inside the
      // shadow DOM.
      if (element.localName == 'slot') {
        const slot = /** @type {!HTMLSlotElement} */ (element);
        // Verify if ShadowDom v1 is supported.
        const distributedNodes = slot.assignedNodes ?
          slot.assignedNodes({flatten: true}) : [];
        for (let i = 0; i < distributedNodes.length; i++) {
          composedTreeWalk(distributedNodes[i], callback, shadowRootAncestor);
        }
        return;
      }
    }

    // If it is neither the parent of a ShadowRoot, a <content> element, a <slot>
    // element, nor a <shadow> element recurse normally.
    let child = node.firstChild;
    while (child != null) {
      composedTreeWalk(child, callback, shadowRootAncestor);
      child = child.nextSibling;
    }
  }

  /**
   * Adds a style element to the node containing the inert specific styles
   * @param {!Node} node
   */
  function addInertStyle(node) {
    if (node.querySelector('style#inert-style, link#inert-style')) {
      return;
    }
    const style = document.createElement('style');
    style.setAttribute('id', 'inert-style');
    style.textContent = '\n'+
                        '[inert] {\n' +
                        '  pointer-events: none;\n' +
                        '  cursor: default;\n' +
                        '}\n' +
                        '\n' +
                        '[inert], [inert] * {\n' +
                        '  -webkit-user-select: none;\n' +
                        '  -moz-user-select: none;\n' +
                        '  -ms-user-select: none;\n' +
                        '  user-select: none;\n' +
                        '}\n';
    node.appendChild(style);
  }

  if (!HTMLElement.prototype.hasOwnProperty('inert')) {
    /** @type {!InertManager} */
    const inertManager = new InertManager(document);
    _activeManager = inertManager;

    // Open shadow roots attached inside an inert subtree must be observed too.
    const nativeAttachShadow = Element.prototype.attachShadow;
    if (nativeAttachShadow) {
      Element.prototype.attachShadow = function(options) {
        const shadowRoot = nativeAttachShadow.call(this, options);
        if (!options || options.mode === 'open') {
          if (_activeManager) {
            _activeManager.shadowRootAttached(this, shadowRoot);
          }
        }
        return shadowRoot;
      };
    }

    Object.defineProperty(HTMLElement.prototype, 'inert', {
      enumerable: true,
      /** @this {!HTMLElement} */
      get: function() {
        return this.hasAttribute('inert');
      },
      /** @this {!HTMLElement} */
      set: function(inert) {
        inertManager.setInert(this, inert);
      },
    });
  }
})();
