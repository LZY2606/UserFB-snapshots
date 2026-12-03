(() => {
  // node_modules/tabbable/dist/index.esm.js
  var candidateSelectors = ["input:not([inert]):not([inert] *)", "select:not([inert]):not([inert] *)", "textarea:not([inert]):not([inert] *)", "a[href]:not([inert]):not([inert] *)", "area[href]:not([inert]):not([inert] *)", "button:not([inert]):not([inert] *)", "[tabindex]:not(slot):not([inert]):not([inert] *)", "audio[controls]:not([inert]):not([inert] *)", "video[controls]:not([inert]):not([inert] *)", '[contenteditable]:not([contenteditable="false"]):not([inert]):not([inert] *)', "details>summary:first-of-type:not([inert]):not([inert] *)", "details:not([inert]):not([inert] *)"];
  var candidateSelector = /* @__PURE__ */ candidateSelectors.join(",");
  var NoElement = typeof Element === "undefined";
  var matches = NoElement ? function() {
  } : Element.prototype.matches || Element.prototype.msMatchesSelector || Element.prototype.webkitMatchesSelector;
  var getRootNode = !NoElement && Element.prototype.getRootNode ? function(element) {
    return element == null || element.getRootNode == null ? void 0 : element.getRootNode();
  } : function(element) {
    return element == null ? void 0 : element.ownerDocument;
  };
  var _isInert = function isInert(node, lookUp) {
    if (lookUp === void 0) {
      lookUp = true;
    }
    var inertAtt = node == null || node.getAttribute == null ? void 0 : node.getAttribute("inert");
    var inert = inertAtt === "" || inertAtt === "true";
    var result = inert || lookUp && node && // closest does not exist on shadow roots, so we fall back to a manual
    // lookup upward, in case it is not defined.
    (typeof node.closest === "function" ? node.closest("[inert]") : _isInert(node.parentNode));
    return result;
  };
  var isContentEditable = function isContentEditable2(node) {
    var _node$getAttribute;
    var attValue = node == null || node.getAttribute == null || (_node$getAttribute = node.getAttribute("contenteditable")) == null ? void 0 : _node$getAttribute.toLowerCase();
    return attValue === "" || attValue === "true" || attValue === "plaintext-only";
  };
  var getCandidates = function getCandidates2(el, includeContainer, filter) {
    if (_isInert(el)) {
      return [];
    }
    var candidates = Array.prototype.slice.apply(el.querySelectorAll(candidateSelector));
    if (includeContainer && matches.call(el, candidateSelector)) {
      candidates.unshift(el);
    }
    candidates = candidates.filter(filter);
    return candidates;
  };
  var _getCandidatesIteratively = function getCandidatesIteratively(elements, includeContainer, options) {
    var candidates = [];
    var elementsToCheck = Array.from(elements);
    while (elementsToCheck.length) {
      var element = elementsToCheck.shift();
      if (_isInert(element, false)) {
        continue;
      }
      if (element.tagName === "SLOT") {
        var assigned = element.assignedElements();
        var content = assigned.length ? assigned : element.children;
        var nestedCandidates = _getCandidatesIteratively(content, true, options);
        if (options.flatten) {
          candidates.push.apply(candidates, nestedCandidates);
        } else {
          candidates.push({
            scopeParent: element,
            candidates: nestedCandidates
          });
        }
      } else {
        var validCandidate = matches.call(element, candidateSelector);
        if (validCandidate && options.filter(element) && (includeContainer || !elements.includes(element))) {
          candidates.push(element);
        }
        var shadowRoot = element.shadowRoot || // check for an undisclosed shadow
        typeof options.getShadowRoot === "function" && options.getShadowRoot(element);
        var validShadowRoot = !_isInert(shadowRoot, false) && (!options.shadowRootFilter || options.shadowRootFilter(element));
        if (shadowRoot && validShadowRoot) {
          var _nestedCandidates = _getCandidatesIteratively(shadowRoot === true ? element.children : shadowRoot.children, true, options);
          if (options.flatten) {
            candidates.push.apply(candidates, _nestedCandidates);
          } else {
            candidates.push({
              scopeParent: element,
              candidates: _nestedCandidates
            });
          }
        } else {
          elementsToCheck.unshift.apply(elementsToCheck, element.children);
        }
      }
    }
    return candidates;
  };
  var hasTabIndex = function hasTabIndex2(node) {
    return !isNaN(parseInt(node.getAttribute("tabindex"), 10));
  };
  var getTabIndex = function getTabIndex2(node) {
    if (!node) {
      throw new Error("No node provided");
    }
    if (node.tabIndex < 0) {
      if ((/^(AUDIO|VIDEO|DETAILS)$/.test(node.tagName) || isContentEditable(node)) && !hasTabIndex(node)) {
        return 0;
      }
    }
    return node.tabIndex;
  };
  var getSortOrderTabIndex = function getSortOrderTabIndex2(node, isScope) {
    var tabIndex = getTabIndex(node);
    if (tabIndex < 0 && isScope && !hasTabIndex(node)) {
      return 0;
    }
    return tabIndex;
  };
  var sortOrderedTabbables = function sortOrderedTabbables2(a, b) {
    return a.tabIndex === b.tabIndex ? a.documentOrder - b.documentOrder : a.tabIndex - b.tabIndex;
  };
  var isInput = function isInput2(node) {
    return node.tagName === "INPUT";
  };
  var isHiddenInput = function isHiddenInput2(node) {
    return isInput(node) && node.type === "hidden";
  };
  var isDetailsWithSummary = function isDetailsWithSummary2(node) {
    var r = node.tagName === "DETAILS" && Array.prototype.slice.apply(node.children).some(function(child) {
      return child.tagName === "SUMMARY";
    });
    return r;
  };
  var getCheckedRadio = function getCheckedRadio2(nodes, form) {
    for (var i = 0; i < nodes.length; i++) {
      if (nodes[i].checked && nodes[i].form === form) {
        return nodes[i];
      }
    }
  };
  var isTabbableRadio = function isTabbableRadio2(node) {
    if (!node.name) {
      return true;
    }
    var radioScope = node.form || getRootNode(node);
    var queryRadios = function queryRadios2(name) {
      return radioScope.querySelectorAll('input[type="radio"][name="' + name + '"]');
    };
    var radioSet;
    if (typeof window !== "undefined" && typeof window.CSS !== "undefined" && typeof window.CSS.escape === "function") {
      radioSet = queryRadios(window.CSS.escape(node.name));
    } else {
      try {
        radioSet = queryRadios(node.name);
      } catch (err) {
        console.error("Looks like you have a radio button with a name attribute containing invalid CSS selector characters and need the CSS.escape polyfill: %s", err.message);
        return false;
      }
    }
    var checked = getCheckedRadio(radioSet, node.form);
    return !checked || checked === node;
  };
  var isRadio = function isRadio2(node) {
    return isInput(node) && node.type === "radio";
  };
  var isNonTabbableRadio = function isNonTabbableRadio2(node) {
    return isRadio(node) && !isTabbableRadio(node);
  };
  var isZeroArea = function isZeroArea2(node) {
    var _node$getBoundingClie = node.getBoundingClientRect(), width = _node$getBoundingClie.width, height = _node$getBoundingClie.height;
    return width === 0 && height === 0;
  };
  var isHidden = function isHidden2(node, _ref) {
    var displayCheck = _ref.displayCheck, getShadowRoot = _ref.getShadowRoot;
    if (displayCheck === "full-native") {
      if ("checkVisibility" in node) {
        var visible = node.checkVisibility({
          // Checking opacity might be desirable for some use cases, but natively,
          // opacity zero elements _are_ focusable and tabbable.
          checkOpacity: false,
          opacityProperty: false,
          contentVisibilityAuto: true,
          visibilityProperty: true,
          // This is an alias for `visibilityProperty`. Contemporary browsers
          // support both. However, this alias has wider browser support (Chrome
          // >= 105 and Firefox >= 106, vs. Chrome >= 121 and Firefox >= 122), so
          // we include it anyway.
          checkVisibilityCSS: true
        });
        return !visible;
      }
    }
    var _getComputedStyle = getComputedStyle(node), visibility = _getComputedStyle.visibility;
    if (visibility === "hidden" || visibility === "collapse") {
      return true;
    }
    var isDirectSummary = matches.call(node, "details>summary:first-of-type");
    var nodeUnderDetails = isDirectSummary ? node.parentElement : node;
    if (matches.call(nodeUnderDetails, "details:not([open]) *")) {
      return true;
    }
    if (!displayCheck || displayCheck === "full" || // full-native can run this branch when it falls through in case
    // Element#checkVisibility is unsupported
    displayCheck === "full-native" || displayCheck === "legacy-full") {
      if (typeof getShadowRoot === "function") {
        var originalNode = node;
        while (node) {
          var parentElement = node.parentElement;
          var rootNode = getRootNode(node);
          if (parentElement && !parentElement.shadowRoot && getShadowRoot(parentElement) === true) {
            return isZeroArea(node);
          } else if (node.assignedSlot) {
            node = node.assignedSlot;
          } else if (!parentElement && rootNode !== node.ownerDocument) {
            node = rootNode.host;
          } else {
            node = parentElement;
          }
        }
        node = originalNode;
      }
      if (node.isConnected) {
        return !node.getClientRects().length;
      }
      if (displayCheck !== "legacy-full") {
        return true;
      }
    } else if (displayCheck === "non-zero-area") {
      return isZeroArea(node);
    }
    return false;
  };
  var isDisabledFromFieldset = function isDisabledFromFieldset2(node) {
    if (/^(INPUT|BUTTON|SELECT|TEXTAREA)$/.test(node.tagName)) {
      var parentNode = node.parentElement;
      while (parentNode) {
        if (parentNode.tagName === "FIELDSET" && parentNode.disabled) {
          for (var i = 0; i < parentNode.children.length; i++) {
            var child = parentNode.children.item(i);
            if (child.tagName === "LEGEND") {
              return matches.call(parentNode, "fieldset[disabled] *") ? true : !child.contains(node);
            }
          }
          return true;
        }
        parentNode = parentNode.parentElement;
      }
    }
    return false;
  };
  var isNodeMatchingSelectorFocusable = function isNodeMatchingSelectorFocusable2(options, node) {
    if (node.disabled || isHiddenInput(node) || isHidden(node, options) || // For a details element with a summary, the summary element gets the focus
    isDetailsWithSummary(node) || isDisabledFromFieldset(node)) {
      return false;
    }
    return true;
  };
  var isNodeMatchingSelectorTabbable = function isNodeMatchingSelectorTabbable2(options, node) {
    if (isNonTabbableRadio(node) || getTabIndex(node) < 0 || !isNodeMatchingSelectorFocusable(options, node)) {
      return false;
    }
    return true;
  };
  var isShadowRootTabbable = function isShadowRootTabbable2(shadowHostNode) {
    var tabIndex = parseInt(shadowHostNode.getAttribute("tabindex"), 10);
    if (isNaN(tabIndex) || tabIndex >= 0) {
      return true;
    }
    return false;
  };
  var _sortByOrder = function sortByOrder(candidates) {
    var regularTabbables = [];
    var orderedTabbables = [];
    candidates.forEach(function(item, i) {
      var isScope = !!item.scopeParent;
      var element = isScope ? item.scopeParent : item;
      var candidateTabindex = getSortOrderTabIndex(element, isScope);
      var elements = isScope ? _sortByOrder(item.candidates) : element;
      if (candidateTabindex === 0) {
        isScope ? regularTabbables.push.apply(regularTabbables, elements) : regularTabbables.push(element);
      } else {
        orderedTabbables.push({
          documentOrder: i,
          tabIndex: candidateTabindex,
          item,
          isScope,
          content: elements
        });
      }
    });
    return orderedTabbables.sort(sortOrderedTabbables).reduce(function(acc, sortable) {
      sortable.isScope ? acc.push.apply(acc, sortable.content) : acc.push(sortable.content);
      return acc;
    }, []).concat(regularTabbables);
  };
  var tabbable = function tabbable2(container, options) {
    options = options || {};
    var candidates;
    if (options.getShadowRoot) {
      candidates = _getCandidatesIteratively([container], options.includeContainer, {
        filter: isNodeMatchingSelectorTabbable.bind(null, options),
        flatten: false,
        getShadowRoot: options.getShadowRoot,
        shadowRootFilter: isShadowRootTabbable
      });
    } else {
      candidates = getCandidates(container, options.includeContainer, isNodeMatchingSelectorTabbable.bind(null, options));
    }
    return _sortByOrder(candidates);
  };
  var focusable = function focusable2(container, options) {
    options = options || {};
    var candidates;
    if (options.getShadowRoot) {
      candidates = _getCandidatesIteratively([container], options.includeContainer, {
        filter: isNodeMatchingSelectorFocusable.bind(null, options),
        flatten: true,
        getShadowRoot: options.getShadowRoot
      });
    } else {
      candidates = getCandidates(container, options.includeContainer, isNodeMatchingSelectorFocusable.bind(null, options));
    }
    return candidates;
  };
  var isTabbable = function isTabbable2(node, options) {
    options = options || {};
    if (!node) {
      throw new Error("No node provided");
    }
    if (matches.call(node, candidateSelector) === false) {
      return false;
    }
    return isNodeMatchingSelectorTabbable(options, node);
  };
  var focusableCandidateSelector = /* @__PURE__ */ candidateSelectors.concat("iframe:not([inert]):not([inert] *)").join(",");
  var isFocusable = function isFocusable2(node, options) {
    options = options || {};
    if (!node) {
      throw new Error("No node provided");
    }
    if (matches.call(node, focusableCandidateSelector) === false) {
      return false;
    }
    return isNodeMatchingSelectorFocusable(options, node);
  };

  // index.js
  var documentInteractions = /* @__PURE__ */ new WeakMap();
  var pendingIsolation = /* @__PURE__ */ new WeakMap();
  var releasePendingIsolation = (activation) => {
    const previous = activation == null ? void 0 : activation.preexistingTrap;
    if (!previous) return;
    const count = pendingIsolation.get(previous);
    if (count === 1) pendingIsolation.delete(previous);
    else pendingIsolation.set(previous, count - 1);
    activation.preexistingTrap = void 0;
  };
  var activeFocusTraps = {
    // Returns the trap from the top of the stack.
    getActiveTrap(trapStack) {
      if ((trapStack == null ? void 0 : trapStack.length) > 0) {
        return trapStack[trapStack.length - 1];
      }
      return null;
    },
    // Pauses the currently active trap, then adds a new trap to the stack.
    activateTrap(trapStack, trap2) {
      const activeTrap = activeFocusTraps.getActiveTrap(trapStack);
      if (trap2 !== activeTrap) {
        activeFocusTraps.pauseTrap(trapStack);
      }
      const trapIndex = trapStack.indexOf(trap2);
      if (trapIndex === -1) {
        trapStack.push(trap2);
      } else {
        trapStack.splice(trapIndex, 1);
        trapStack.push(trap2);
      }
    },
    // Removes the trap from the top of the stack, then unpauses the next trap down.
    deactivateTrap(trapStack, trap2) {
      const trapIndex = trapStack.indexOf(trap2);
      if (trapIndex !== -1) {
        trapStack.splice(trapIndex, 1);
      }
      activeFocusTraps.unpauseTrap(trapStack);
    },
    // Pauses the trap at the top of the stack.
    pauseTrap(trapStack) {
      const activeTrap = activeFocusTraps.getActiveTrap(trapStack);
      activeTrap == null ? void 0 : activeTrap._setPausedState(true);
    },
    // Unpauses the trap at the top of the stack.
    unpauseTrap(trapStack) {
      const activeTrap = activeFocusTraps.getActiveTrap(trapStack);
      if (activeTrap && !activeTrap._isManuallyPaused()) {
        activeTrap._setPausedState(false);
      }
    }
  };
  var isSelectableInput = function(node) {
    return node.tagName && node.tagName.toLowerCase() === "input" && typeof node.select === "function";
  };
  var isEscapeEvent = function(e) {
    return (e == null ? void 0 : e.key) === "Escape" || (e == null ? void 0 : e.key) === "Esc" || (e == null ? void 0 : e.keyCode) === 27;
  };
  var isTabEvent = function(e) {
    return (e == null ? void 0 : e.key) === "Tab" || (e == null ? void 0 : e.keyCode) === 9;
  };
  var isKeyForward = function(e) {
    return isTabEvent(e) && !e.shiftKey;
  };
  var isKeyBackward = function(e) {
    return isTabEvent(e) && e.shiftKey;
  };
  var delay = function(fn) {
    return setTimeout(fn, 0);
  };
  var valueOrHandler = function(value, ...params) {
    return typeof value === "function" ? value(...params) : value;
  };
  var getActualTarget = function(event) {
    return event.target.shadowRoot && typeof event.composedPath === "function" ? event.composedPath()[0] : event.target;
  };
  var internalTrapStack = [];
  var buildGlobalTabbableOrder = function(containerGroups) {
    const entries = [];
    const seenNodes = /* @__PURE__ */ new Set();
    containerGroups.forEach((group, containerIndex) => {
      group.tabbableNodes.forEach((node) => {
        if (seenNodes.has(node)) {
          return;
        }
        seenNodes.add(node);
        const treeRank = group.focusableNodes.indexOf(node);
        entries.push({
          node,
          tabIndex: getTabIndex(node),
          containerIndex,
          treeRank: treeRank === -1 ? Number.MAX_SAFE_INTEGER : treeRank
        });
      });
    });
    entries.sort((a, b) => {
      const aPositive = a.tabIndex > 0 ? 0 : 1;
      const bPositive = b.tabIndex > 0 ? 0 : 1;
      if (aPositive !== bPositive) {
        return aPositive - bPositive;
      }
      if (a.tabIndex !== b.tabIndex) {
        return a.tabIndex - b.tabIndex;
      }
      if (a.containerIndex !== b.containerIndex) {
        return a.containerIndex - b.containerIndex;
      }
      return a.treeRank - b.treeRank;
    });
    return entries.map((entry) => entry.node);
  };
  var createFocusTrap = function(elements, userOptions) {
    var _a;
    const doc = (userOptions == null ? void 0 : userOptions.document) || document;
    const trapStack = (userOptions == null ? void 0 : userOptions.trapStack) || internalTrapStack;
    const config = {
      returnFocusOnDeactivate: true,
      escapeDeactivates: true,
      delayInitialFocus: true,
      delayReturnFocus: true,
      isolateSubtrees: false,
      // Opt-in: navigate all containers as one globally ordered sequence instead
      // of the legacy per-container rules (which reject positive tabindexes in
      // multi-container traps). Defaults to `false` to preserve existing behavior.
      globalTabOrder: false,
      isKeyForward,
      isKeyBackward,
      ...userOptions
    };
    const globalTabOrderEnabled = config.globalTabOrder === true || config.globalTabIndexOrder === true || config.crossContainerTabOrder === true || config.unifiedTabOrder === true || config.multiContainerTabOrder === true || config.tabOrder === "global" || config.tabOrder === "global-order";
    const effectiveTabbableOptions = globalTabOrderEnabled ? { getShadowRoot: true, ...(_a = config.tabbableOptions) != null ? _a : {} } : config.tabbableOptions;
    const state = {
      // containers given to createFocusTrap()
      /** @type {Array<HTMLElement>} */
      containers: [],
      // list of objects identifying tabbable nodes in `containers` in the trap
      // NOTE: it's possible that a group has no tabbable nodes if nodes get removed while the trap
      //  is active, but the trap should never get to a state where there isn't at least one group
      //  with at least one tabbable node in it (that would lead to an error condition that would
      //  result in an error being thrown)
      /** @type {Array<{
       *    container: HTMLElement,
       *    tabbableNodes: Array<HTMLElement>, // empty if none
       *    focusableNodes: Array<HTMLElement>, // empty if none
       *    posTabIndexesFound: boolean,
       *    firstTabbableNode: HTMLElement|undefined,
       *    lastTabbableNode: HTMLElement|undefined,
       *    firstDomTabbableNode: HTMLElement|undefined,
       *    lastDomTabbableNode: HTMLElement|undefined,
       *    nextTabbableNode: (node: HTMLElement, forward: boolean) => HTMLElement|undefined
       *  }>}
       */
      containerGroups: [],
      // same order/length as `containers` list
      // references to objects in `containerGroups`, but only those that actually have
      //  tabbable nodes in them
      // NOTE: same order as `containers` and `containerGroups`, but __not necessarily__
      //  the same length
      tabbableGroups: [],
      // The single deduplicated, globally ordered candidate sequence used only when
      //  the opt-in `globalTabOrder` mode is enabled. Rebuilt on every
      //  `updateTabbableNodes()` call (i.e. before each navigation round) so it
      //  always reflects the current effective set. Empty in default mode.
      /** @type {Array<HTMLElement>} */
      globalTabbableNodes: [],
      // references to nodes that are siblings to the ancestors of this trap's containers.
      /** @type {Set<HTMLElement>} */
      adjacentElements: /* @__PURE__ */ new Set(),
      // references to nodes that were inert or aria-hidden before the trap was activated.
      /** @type {Set<HTMLElement>} */
      alreadySilent: /* @__PURE__ */ new Set(),
      subtreeIsolated: false,
      // Tracks the current activation and any prior trap whose isolation it suspended.
      activation: void 0,
      nodeFocusedBeforeActivation: null,
      mostRecentlyFocusedNode: null,
      active: false,
      paused: false,
      manuallyPaused: false,
      // timer ID for when delayInitialFocus is true and initial focus in this trap
      //  has been delayed during activation
      delayInitialFocusTimer: void 0,
      // unique token for the unpause in progress, if any, so a cancelled unpause (e.g. the trap
      //  was deactivated or paused again before it finished) doesn't finish later
      unpausing: void 0,
      // the most recent KeyboardEvent for the configured nav key (typically [SHIFT+]TAB), if any
      recentNavEvent: void 0
    };
    let trap2;
    const getOption = (configOverrideOptions, optionName, configOptionName) => {
      return configOverrideOptions && configOverrideOptions[optionName] !== void 0 ? configOverrideOptions[optionName] : config[configOptionName || optionName];
    };
    const findContainerIndex = function(element, event) {
      const composedPath = typeof (event == null ? void 0 : event.composedPath) === "function" ? event.composedPath() : void 0;
      return state.containerGroups.findIndex(
        ({ container, tabbableNodes }) => container.contains(element) || // fall back to explicit tabbable search which will take into consideration any
        //  web components if the `tabbableOptions.getShadowRoot` option was used for
        //  the trap, enabling shadow DOM support in tabbable (`Node.contains()` doesn't
        //  look inside web components even if open)
        (composedPath == null ? void 0 : composedPath.includes(container)) || tabbableNodes.find((node) => node === element)
      );
    };
    const getNodeForOption = function(optionName, { hasFallback = false, params = [] } = {}) {
      let optionValue = config[optionName];
      if (typeof optionValue === "function") {
        optionValue = optionValue(...params);
      }
      if (optionValue === true) {
        optionValue = void 0;
      }
      if (!optionValue) {
        if (optionValue === void 0 || optionValue === false) {
          return optionValue;
        }
        throw new Error(
          `\`${optionName}\` was specified but was not a node, or did not return a node`
        );
      }
      let node = optionValue;
      if (typeof optionValue === "string") {
        try {
          node = doc.querySelector(optionValue);
        } catch (err) {
          throw new Error(
            `\`${optionName}\` appears to be an invalid selector; error="${err.message}"`,
            { cause: err }
          );
        }
        if (!node) {
          if (!hasFallback) {
            throw new Error(
              `\`${optionName}\` as selector refers to no known node`
            );
          }
        }
      }
      return node;
    };
    const getActiveElement = function(el) {
      const activeElement = el.activeElement;
      if (!activeElement) {
        return null;
      }
      if (activeElement.shadowRoot && activeElement.shadowRoot.activeElement !== null) {
        return getActiveElement(activeElement.shadowRoot);
      }
      return activeElement;
    };
    const getInitialFocusNode = function() {
      let node = getNodeForOption("initialFocus", { hasFallback: true });
      if (node === false) {
        return false;
      }
      if (node === void 0 || node && !isFocusable(node, effectiveTabbableOptions)) {
        const activeElement = getActiveElement(doc);
        if (findContainerIndex(activeElement) >= 0) {
          node = activeElement;
        } else if (globalTabOrderEnabled && state.globalTabbableNodes.length > 0) {
          node = state.globalTabbableNodes[0];
        } else {
          const firstTabbableGroup = state.tabbableGroups[0];
          const firstTabbableNode = firstTabbableGroup && firstTabbableGroup.firstTabbableNode;
          node = firstTabbableNode || getNodeForOption("fallbackFocus");
        }
      } else if (node === null) {
        node = getNodeForOption("fallbackFocus");
      }
      if (!node) {
        throw new Error(
          "Your focus-trap needs to have at least one focusable element"
        );
      }
      return node;
    };
    const updateTabbableNodes = function() {
      state.containerGroups = state.containers.map((container) => {
        const tabbableNodes = tabbable(container, effectiveTabbableOptions);
        const focusableNodes = focusable(container, effectiveTabbableOptions);
        const firstTabbableNode = tabbableNodes.length > 0 ? tabbableNodes[0] : void 0;
        const lastTabbableNode = tabbableNodes.length > 0 ? tabbableNodes[tabbableNodes.length - 1] : void 0;
        const firstDomTabbableNode = focusableNodes.find(
          (node) => isTabbable(node)
        );
        const lastDomTabbableNode = focusableNodes.slice().reverse().find((node) => isTabbable(node));
        const posTabIndexesFound = !!tabbableNodes.find(
          (node) => getTabIndex(node) > 0
        );
        return {
          container,
          tabbableNodes,
          focusableNodes,
          /** True if at least one node with positive `tabindex` was found in this container. */
          posTabIndexesFound,
          /** First tabbable node in container, __tabindex__ order; `undefined` if none. */
          firstTabbableNode,
          /** Last tabbable node in container, __tabindex__ order; `undefined` if none. */
          lastTabbableNode,
          // NOTE: DOM order is NOT NECESSARILY "document position" order, but figuring that out
          //  would require more than just https://developer.mozilla.org/en-US/docs/Web/API/Node/compareDocumentPosition
          //  because that API doesn't work with Shadow DOM as well as it should (@see
          //  https://github.com/whatwg/dom/issues/320) and since this first/last is only needed, so far,
          //  to address an edge case related to positive tabindex support, this seems like a much easier,
          //  "close enough most of the time" alternative for positive tabindexes which should generally
          //  be avoided anyway...
          /** First tabbable node in container, __DOM__ order; `undefined` if none. */
          firstDomTabbableNode,
          /** Last tabbable node in container, __DOM__ order; `undefined` if none. */
          lastDomTabbableNode,
          /**
           * Finds the __tabbable__ node that follows the given node in the specified direction,
           *  in this container, if any.
           * @param {HTMLElement} node
           * @param {boolean} [forward] True if going in forward tab order; false if going
           *  in reverse.
           * @returns {HTMLElement|undefined} The next tabbable node, if any.
           */
          nextTabbableNode(node, forward = true) {
            const nodeIdx = tabbableNodes.indexOf(node);
            if (nodeIdx < 0) {
              if (forward) {
                return focusableNodes.slice(focusableNodes.indexOf(node) + 1).find((el) => isTabbable(el));
              }
              return focusableNodes.slice(0, focusableNodes.indexOf(node)).reverse().find((el) => isTabbable(el));
            }
            return tabbableNodes[nodeIdx + (forward ? 1 : -1)];
          }
        };
      });
      state.tabbableGroups = state.containerGroups.filter(
        (group) => group.tabbableNodes.length > 0
      );
      if (!globalTabOrderEnabled && state.tabbableGroups.length <= 0 && !getNodeForOption("fallbackFocus")) {
        throw new Error(
          "Your focus-trap must have at least one container with at least one tabbable node in it at all times"
        );
      }
      if (!globalTabOrderEnabled && state.containerGroups.find((g) => g.posTabIndexesFound) && state.containerGroups.length > 1) {
        throw new Error(
          "At least one node with a positive tabindex was found in one of your focus-trap's multiple containers. Positive tabindexes are only supported in single-container focus-traps."
        );
      }
      state.globalTabbableNodes = globalTabOrderEnabled ? buildGlobalTabbableOrder(state.containerGroups) : [];
    };
    const tryFocus = function(node) {
      if (node === false) {
        return;
      }
      if (node === getActiveElement(doc)) {
        state.mostRecentlyFocusedNode = node;
        return;
      }
      if (!node || !node.focus) {
        tryFocus(getInitialFocusNode());
        return;
      }
      node.focus({ preventScroll: !!config.preventScroll });
      state.mostRecentlyFocusedNode = node;
      if (isSelectableInput(node)) {
        node.select();
      }
    };
    const getReturnFocusNode = function(previousActiveElement) {
      const node = getNodeForOption("setReturnFocus", {
        params: [previousActiveElement]
      });
      return node ? node : node === false ? false : previousActiveElement;
    };
    const findGlobalNavNode = function({ target, isBackward = false }) {
      const nodes = state.globalTabbableNodes;
      if (nodes.length === 0) {
        return getNodeForOption("fallbackFocus");
      }
      const currentIndex = target ? nodes.indexOf(target) : -1;
      if (currentIndex === -1) {
        return isBackward ? nodes[nodes.length - 1] : nodes[0];
      }
      const nextIndex = (currentIndex + (isBackward ? -1 : 1) + nodes.length) % nodes.length;
      return nodes[nextIndex];
    };
    const findNextNavNode = function({ target, event, isBackward = false }) {
      target = target || getActualTarget(event);
      updateTabbableNodes();
      if (globalTabOrderEnabled) {
        return findGlobalNavNode({ target, isBackward });
      }
      let destinationNode = null;
      if (state.tabbableGroups.length > 0) {
        const containerIndex = findContainerIndex(target, event);
        const containerGroup = containerIndex >= 0 ? state.containerGroups[containerIndex] : void 0;
        if (containerIndex < 0) {
          if (isBackward) {
            destinationNode = state.tabbableGroups[state.tabbableGroups.length - 1].lastTabbableNode;
          } else {
            destinationNode = state.tabbableGroups[0].firstTabbableNode;
          }
        } else if (isBackward) {
          let startOfGroupIndex = state.tabbableGroups.findIndex(
            ({ firstTabbableNode }) => target === firstTabbableNode
          );
          if (startOfGroupIndex < 0 && (containerGroup.container === target || isFocusable(target, effectiveTabbableOptions) && !isTabbable(target, effectiveTabbableOptions) && !containerGroup.nextTabbableNode(target, false))) {
            startOfGroupIndex = Math.max(
              0,
              state.tabbableGroups.findIndex(
                (group) => state.containerGroups.indexOf(group) >= containerIndex
              )
            );
          }
          if (startOfGroupIndex >= 0) {
            const destinationGroupIndex = startOfGroupIndex === 0 ? state.tabbableGroups.length - 1 : startOfGroupIndex - 1;
            const destinationGroup = state.tabbableGroups[destinationGroupIndex];
            destinationNode = getTabIndex(target) >= 0 ? destinationGroup.lastTabbableNode : destinationGroup.lastDomTabbableNode;
          } else if (!isTabEvent(event)) {
            destinationNode = containerGroup.nextTabbableNode(target, false);
          }
        } else {
          let lastOfGroupIndex = state.tabbableGroups.findIndex(
            ({ lastTabbableNode }) => target === lastTabbableNode
          );
          if (lastOfGroupIndex < 0 && (containerGroup.container === target || isFocusable(target, effectiveTabbableOptions) && !isTabbable(target, effectiveTabbableOptions) && !containerGroup.nextTabbableNode(target))) {
            const nextGroupIndex = state.tabbableGroups.findIndex(
              (group) => state.containerGroups.indexOf(group) > containerIndex
            );
            lastOfGroupIndex = nextGroupIndex > 0 ? nextGroupIndex - 1 : state.tabbableGroups.length - 1;
          }
          if (lastOfGroupIndex >= 0) {
            const destinationGroupIndex = lastOfGroupIndex === state.tabbableGroups.length - 1 ? 0 : lastOfGroupIndex + 1;
            const destinationGroup = state.tabbableGroups[destinationGroupIndex];
            destinationNode = getTabIndex(target) >= 0 ? destinationGroup.firstTabbableNode : destinationGroup.firstDomTabbableNode;
          } else if (!isTabEvent(event)) {
            destinationNode = containerGroup.nextTabbableNode(target);
          }
        }
      } else {
        destinationNode = getNodeForOption("fallbackFocus");
      }
      return destinationNode;
    };
    const checkPointerDown = function(e) {
      const target = getActualTarget(e);
      if (findContainerIndex(target, e) >= 0) {
        return;
      }
      if (valueOrHandler(config.clickOutsideDeactivates, e)) {
        trap2.deactivate({
          // NOTE: by setting `returnFocus: false`, deactivate() will do nothing,
          //  which will result in the outside click setting focus to the node
          //  that was clicked (and if not focusable, to "nothing"); by setting
          //  `returnFocus: true`, we'll attempt to re-focus the node originally-focused
          //  on activation (or the configured `setReturnFocus` node), whether the
          //  outside click was on a focusable node or not
          returnFocus: config.returnFocusOnDeactivate
        });
        return;
      }
      if (valueOrHandler(config.allowOutsideClick, e)) {
        return;
      }
      e.preventDefault();
    };
    const checkFocusIn = function(event) {
      const target = getActualTarget(event);
      const targetContained = findContainerIndex(target, event) >= 0;
      if (targetContained || target instanceof Document) {
        if (targetContained) {
          state.mostRecentlyFocusedNode = target;
        }
      } else {
        event.stopImmediatePropagation();
        if (globalTabOrderEnabled) {
          const globalNextNode = findNextNavNode({
            target: state.mostRecentlyFocusedNode,
            event,
            isBackward: config.isKeyBackward(state.recentNavEvent)
          });
          if (globalNextNode) {
            tryFocus(globalNextNode);
          } else if (state.mostRecentlyFocusedNode) {
            tryFocus(state.mostRecentlyFocusedNode);
          } else {
            try {
              tryFocus(getInitialFocusNode());
            } catch (e) {
            }
          }
          state.recentNavEvent = void 0;
          return;
        }
        let nextNode;
        let navAcrossContainers = true;
        if (state.mostRecentlyFocusedNode) {
          if (getTabIndex(state.mostRecentlyFocusedNode) > 0) {
            const mruContainerIdx = findContainerIndex(
              state.mostRecentlyFocusedNode
            );
            const { tabbableNodes } = state.containerGroups[mruContainerIdx];
            if (tabbableNodes.length > 0) {
              const mruTabIdx = tabbableNodes.findIndex(
                (node) => node === state.mostRecentlyFocusedNode
              );
              if (mruTabIdx >= 0) {
                if (config.isKeyForward(state.recentNavEvent)) {
                  if (mruTabIdx + 1 < tabbableNodes.length) {
                    nextNode = tabbableNodes[mruTabIdx + 1];
                    navAcrossContainers = false;
                  }
                } else {
                  if (mruTabIdx - 1 >= 0) {
                    nextNode = tabbableNodes[mruTabIdx - 1];
                    navAcrossContainers = false;
                  }
                }
              }
            }
          } else {
            if (!state.containerGroups.some(
              (g) => g.tabbableNodes.some((n) => getTabIndex(n) > 0)
            )) {
              navAcrossContainers = false;
            }
          }
        } else {
          navAcrossContainers = false;
        }
        if (navAcrossContainers) {
          nextNode = findNextNavNode({
            // move FROM the MRU node, not event-related node (which will be the node that is
            //  outside the trap causing the focus escape we're trying to fix)
            target: state.mostRecentlyFocusedNode,
            isBackward: config.isKeyBackward(state.recentNavEvent)
          });
        }
        if (nextNode) {
          tryFocus(nextNode);
        } else {
          tryFocus(state.mostRecentlyFocusedNode || getInitialFocusNode());
        }
      }
      state.recentNavEvent = void 0;
    };
    const checkKeyNav = function(event, isBackward = false) {
      state.recentNavEvent = event;
      const destinationNode = findNextNavNode({ event, isBackward });
      if (destinationNode) {
        if (isTabEvent(event)) {
          event.preventDefault();
        }
        tryFocus(destinationNode);
      } else if (globalTabOrderEnabled && isTabEvent(event)) {
        event.preventDefault();
        if (state.mostRecentlyFocusedNode) {
          tryFocus(state.mostRecentlyFocusedNode);
        }
      }
    };
    const checkTabKey = function(event) {
      if (config.isKeyForward(event) || config.isKeyBackward(event)) {
        checkKeyNav(event, config.isKeyBackward(event));
      }
    };
    const checkEscapeKey = function(event) {
      if (isEscapeEvent(event) && valueOrHandler(config.escapeDeactivates, event) !== false) {
        event.preventDefault();
        trap2.deactivate();
      }
    };
    const checkClick = function(e) {
      const target = getActualTarget(e);
      if (findContainerIndex(target, e) >= 0) {
        return;
      }
      if (valueOrHandler(config.clickOutsideDeactivates, e)) {
        return;
      }
      if (valueOrHandler(config.allowOutsideClick, e)) {
        return;
      }
      e.preventDefault();
      e.stopImmediatePropagation();
    };
    const addListeners = function() {
      if (!state.active) {
        return;
      }
      activeFocusTraps.activateTrap(trapStack, trap2);
      if (state.paused) {
        return;
      }
      let promise;
      if (config.delayInitialFocus) {
        promise = new Promise((resolve) => {
          state.delayInitialFocusTimer = delay(function() {
            tryFocus(getInitialFocusNode());
            resolve();
          });
        });
      } else {
        tryFocus(getInitialFocusNode());
        if (!state.active || state.paused) {
          return;
        }
      }
      doc.addEventListener("focusin", checkFocusIn, true);
      doc.addEventListener("mousedown", checkPointerDown, {
        capture: true,
        passive: false
      });
      doc.addEventListener("touchstart", checkPointerDown, {
        capture: true,
        passive: false
      });
      doc.addEventListener("click", checkClick, {
        capture: true,
        passive: false
      });
      doc.addEventListener("keydown", checkTabKey, {
        capture: true,
        passive: false
      });
      doc.addEventListener("keydown", checkEscapeKey);
      return promise;
    };
    const collectAdjacentElements = function(containers) {
      if (state.active && !state.paused) {
        trap2._setSubtreeIsolation(false);
      }
      state.adjacentElements.clear();
      state.alreadySilent.clear();
      const containerAncestors = /* @__PURE__ */ new Set();
      const adjacentElements = /* @__PURE__ */ new Set();
      for (const container of containers) {
        containerAncestors.add(container);
        let insideShadowRoot = typeof ShadowRoot !== "undefined" && container.getRootNode() instanceof ShadowRoot;
        let current = container;
        while (current) {
          containerAncestors.add(current);
          let parent = current.parentElement;
          let siblings = [];
          if (parent) {
            siblings = parent.children;
          } else if (!parent && insideShadowRoot) {
            siblings = current.getRootNode().children;
            parent = current.getRootNode().host;
            insideShadowRoot = typeof ShadowRoot !== "undefined" && parent.getRootNode() instanceof ShadowRoot;
          }
          for (const child of siblings) {
            adjacentElements.add(child);
          }
          current = parent;
        }
      }
      containerAncestors.forEach((el) => {
        adjacentElements.delete(el);
      });
      state.adjacentElements = adjacentElements;
    };
    const removeListeners = function() {
      if (!state.active) {
        return;
      }
      doc.removeEventListener("focusin", checkFocusIn, true);
      doc.removeEventListener("mousedown", checkPointerDown, true);
      doc.removeEventListener("touchstart", checkPointerDown, true);
      doc.removeEventListener("click", checkClick, true);
      doc.removeEventListener("keydown", checkTabKey, true);
      doc.removeEventListener("keydown", checkEscapeKey);
      return trap2;
    };
    const checkDomRemoval = function(mutations) {
      const focusedNode = state.mostRecentlyFocusedNode;
      if (!focusedNode) {
        return;
      }
      const isFocusedNodeRemoved = mutations.some(function(mutation) {
        const removedNodes = Array.from(mutation.removedNodes);
        return removedNodes.some(function(node) {
          return node === focusedNode || typeof node.contains === "function" && node.contains(focusedNode);
        });
      });
      if (isFocusedNodeRemoved && state.containers.some(function(container) {
        return container == null ? void 0 : container.isConnected;
      })) {
        try {
          updateTabbableNodes();
          const initialFocusNode = getInitialFocusNode();
          tryFocus(initialFocusNode);
        } catch (e) {
        }
      }
    };
    const mutationObserver = typeof window !== "undefined" && "MutationObserver" in window ? new MutationObserver(checkDomRemoval) : void 0;
    const updateObservedNodes = function() {
      if (!mutationObserver) {
        return;
      }
      mutationObserver.disconnect();
      if (state.active && !state.paused) {
        state.containers.map(function(container) {
          mutationObserver.observe(container, {
            subtree: true,
            childList: true
          });
        });
      }
    };
    trap2 = {
      get active() {
        return state.active;
      },
      get paused() {
        return state.paused;
      },
      activate(activateOptions) {
        var _a2, _b;
        if (state.active) {
          return this;
        }
        const activation = {};
        state.activation = activation;
        documentInteractions.set(doc, {});
        const onActivate = getOption(activateOptions, "onActivate");
        const onPostActivate = getOption(activateOptions, "onPostActivate");
        const checkCanFocusTrap = getOption(activateOptions, "checkCanFocusTrap");
        const preexistingTrap = activeFocusTraps.getActiveTrap(trapStack);
        let revertState = false;
        if (preexistingTrap && !preexistingTrap.paused) {
          (_a2 = preexistingTrap._setSubtreeIsolation) == null ? void 0 : _a2.call(preexistingTrap, false);
          revertState = true;
          activation.preexistingTrap = preexistingTrap;
          pendingIsolation.set(
            preexistingTrap,
            (pendingIsolation.get(preexistingTrap) || 0) + 1
          );
        }
        try {
          if (!checkCanFocusTrap) {
            updateTabbableNodes();
          }
          state.active = true;
          state.paused = false;
          state.nodeFocusedBeforeActivation = getActiveElement(doc);
          onActivate == null ? void 0 : onActivate({ trap: trap2 });
          const finishActivation = () => {
            if (!state.active || state.activation !== activation) {
              return;
            }
            if (checkCanFocusTrap) {
              updateTabbableNodes();
            }
            const afterListeners = () => {
              if (!state.active || state.activation !== activation) {
                return;
              }
              if (!state.paused) {
                trap2._setSubtreeIsolation(true);
              }
              updateObservedNodes();
              onPostActivate == null ? void 0 : onPostActivate({ trap: trap2 });
            };
            releasePendingIsolation(activation);
            const listenersPromise = addListeners();
            if (listenersPromise) {
              listenersPromise.then(afterListeners);
            } else {
              afterListeners();
            }
          };
          if (checkCanFocusTrap) {
            checkCanFocusTrap(state.containers.concat()).then(
              finishActivation,
              finishActivation
            );
            return this;
          }
          finishActivation();
        } catch (error) {
          releasePendingIsolation(activation);
          if (preexistingTrap === activeFocusTraps.getActiveTrap(trapStack) && revertState && !pendingIsolation.has(preexistingTrap)) {
            (_b = preexistingTrap._setSubtreeIsolation) == null ? void 0 : _b.call(preexistingTrap, true);
          }
          throw error;
        }
        return this;
      },
      deactivate(deactivateOptions) {
        var _a2, _b;
        if (!state.active) {
          return this;
        }
        const options = {
          onDeactivate: config.onDeactivate,
          onPostDeactivate: config.onPostDeactivate,
          checkCanReturnFocus: config.checkCanReturnFocus,
          ...deactivateOptions
        };
        clearTimeout(state.delayInitialFocusTimer);
        state.delayInitialFocusTimer = void 0;
        state.unpausing = void 0;
        if (!state.paused) {
          trap2._setSubtreeIsolation(false);
        }
        state.alreadySilent.clear();
        removeListeners();
        state.active = false;
        state.paused = false;
        updateObservedNodes();
        const activation = state.activation;
        const interaction = {};
        documentInteractions.set(doc, interaction);
        activeFocusTraps.deactivateTrap(trapStack, trap2);
        const preexistingTrap = (_a2 = state.activation) == null ? void 0 : _a2.preexistingTrap;
        releasePendingIsolation(state.activation);
        if (!pendingIsolation.has(preexistingTrap) && preexistingTrap === activeFocusTraps.getActiveTrap(trapStack) && (preexistingTrap == null ? void 0 : preexistingTrap.active) && !preexistingTrap.paused) {
          (_b = preexistingTrap._setSubtreeIsolation) == null ? void 0 : _b.call(preexistingTrap, true);
        }
        const onDeactivate = getOption(options, "onDeactivate");
        const onPostDeactivate = getOption(options, "onPostDeactivate");
        const checkCanReturnFocus = getOption(options, "checkCanReturnFocus");
        const delayReturnFocus = getOption(options, "delayReturnFocus");
        const returnFocus = getOption(
          options,
          "returnFocus",
          "returnFocusOnDeactivate"
        );
        onDeactivate == null ? void 0 : onDeactivate({ trap: trap2 });
        const completeDeactivation = () => {
          if (returnFocus && state.activation === activation && documentInteractions.get(doc) === interaction) {
            const returnNode = getReturnFocusNode(
              state.nodeFocusedBeforeActivation
            );
            if (state.activation === activation && documentInteractions.get(doc) === interaction) {
              tryFocus(returnNode);
            }
          }
          onPostDeactivate == null ? void 0 : onPostDeactivate({ trap: trap2 });
        };
        const finishDeactivation = () => {
          if (delayReturnFocus && returnFocus) {
            delay(completeDeactivation);
          } else {
            completeDeactivation();
          }
        };
        if (returnFocus && checkCanReturnFocus) {
          checkCanReturnFocus(
            getReturnFocusNode(state.nodeFocusedBeforeActivation)
          ).then(finishDeactivation, finishDeactivation);
          return this;
        }
        finishDeactivation();
        return this;
      },
      pause(pauseOptions) {
        if (!state.active) {
          return this;
        }
        state.manuallyPaused = true;
        return this._setPausedState(true, pauseOptions);
      },
      unpause(unpauseOptions) {
        if (!state.active) {
          return this;
        }
        state.manuallyPaused = false;
        if (trapStack[trapStack.length - 1] !== this) {
          return this;
        }
        if (state.paused) {
          documentInteractions.set(doc, {});
        }
        return this._setPausedState(false, unpauseOptions);
      },
      updateContainerElements(containerElements) {
        const elementsAsArray = [].concat(containerElements).filter(Boolean);
        state.containers = elementsAsArray.map(
          (element) => typeof element === "string" ? doc.querySelector(element) : element
        );
        if (config.isolateSubtrees) {
          collectAdjacentElements(state.containers);
        }
        if (state.active) {
          updateTabbableNodes();
          if (!state.paused) {
            trap2._setSubtreeIsolation(true);
          }
        }
        updateObservedNodes();
        return this;
      }
    };
    Object.defineProperties(trap2, {
      _isManuallyPaused: {
        value() {
          return state.manuallyPaused;
        }
      },
      _setPausedState: {
        value(paused, options) {
          if (state.paused === paused) {
            return this;
          }
          state.paused = paused;
          if (paused) {
            const onPause = getOption(options, "onPause");
            const onPostPause = getOption(options, "onPostPause");
            onPause == null ? void 0 : onPause({ trap: trap2 });
            state.unpausing = void 0;
            removeListeners();
            trap2._setSubtreeIsolation(false);
            updateObservedNodes();
            onPostPause == null ? void 0 : onPostPause({ trap: trap2 });
          } else {
            const onUnpause = getOption(options, "onUnpause");
            const onPostUnpause = getOption(options, "onPostUnpause");
            const unpausing = {};
            state.unpausing = unpausing;
            onUnpause == null ? void 0 : onUnpause({ trap: trap2 });
            if (state.unpausing !== unpausing) {
              return this;
            }
            const finishUnpause = () => {
              if (!state.active || state.paused) {
                return;
              }
              updateTabbableNodes();
              const afterListeners = () => {
                if (state.unpausing !== unpausing) {
                  return;
                }
                if (!pendingIsolation.has(trap2)) {
                  trap2._setSubtreeIsolation(true);
                }
                updateObservedNodes();
                onPostUnpause == null ? void 0 : onPostUnpause({ trap: trap2 });
              };
              const listenersPromise = addListeners();
              if (listenersPromise) {
                listenersPromise.then(afterListeners);
              } else {
                afterListeners();
              }
            };
            finishUnpause();
          }
          return this;
        }
      },
      _setSubtreeIsolation: {
        value(isEnabled) {
          if (config.isolateSubtrees) {
            if (state.subtreeIsolated === isEnabled) {
              return;
            }
            state.subtreeIsolated = isEnabled;
            state.adjacentElements.forEach((el) => {
              var _a2;
              if (isEnabled) {
                switch (config.isolateSubtrees) {
                  case "aria-hidden":
                    if (el.ariaHidden === "true" || ((_a2 = el.getAttribute("aria-hidden")) == null ? void 0 : _a2.toLowerCase()) === "true") {
                      state.alreadySilent.add(el);
                    }
                    el.setAttribute("aria-hidden", "true");
                    break;
                  default:
                    if (el.inert || el.hasAttribute("inert")) {
                      state.alreadySilent.add(el);
                    }
                    el.setAttribute("inert", true);
                    break;
                }
              } else {
                if (state.alreadySilent.has(el)) {
                } else {
                  switch (config.isolateSubtrees) {
                    case "aria-hidden":
                      el.removeAttribute("aria-hidden");
                      break;
                    default:
                      el.removeAttribute("inert");
                      break;
                  }
                }
              }
            });
          }
        }
      }
    });
    trap2.updateContainerElements(elements);
    return trap2;
  };

  // docs/global-tab-order.standalone.js
  var panelA = document.getElementById("panel-a");
  var panelB = document.getElementById("panel-b");
  var logEl = document.getElementById("focus-log");
  var statusEl = document.getElementById("trap-status");
  var GlobalOrderSlotHost = class extends HTMLElement {
    constructor() {
      super();
      const shadowRoot = this.attachShadow({ mode: "open" });
      shadowRoot.innerHTML = `
      <style>
        :host { display: block; margin: 0.75rem 0; padding: 0.6rem;
          border: 1px dashed #8a6d3b; border-radius: 8px; background: #fcf8e3; }
        .slot-row { display: flex; flex-wrap: wrap; gap: 0.4rem; margin-top: 0.4rem; }
        .slot-label { font-size: 0.75rem; color: #8a6d3b; font-weight: 700; }
      </style>
      <button id="shadow-only" type="button" tabindex="1">shadow-only button</button>
      <div class="slot-row">
        <span class="slot-label">slot-a \u2192</span>
        <slot name="slot-a"></slot>
      </div>
      <div class="slot-row">
        <span class="slot-label">slot-b \u2192</span>
        <slot name="slot-b"></slot>
      </div>
    `;
    }
  };
  if (!customElements.get("global-order-slot-host")) {
    customElements.define("global-order-slot-host", GlobalOrderSlotHost);
  }
  var trap = createFocusTrap([panelA, panelB], {
    globalTabOrder: true,
    allowOutsideClick: true,
    delayInitialFocus: false,
    onActivate: () => {
      statusEl.textContent = "trap active \u2014 Tab / Shift+Tab navigate the global sequence";
      statusEl.className = "status is-active";
      log("\u2014 trap activated \u2014");
    },
    onDeactivate: () => {
      statusEl.textContent = "trap inactive";
      statusEl.className = "status";
      log("\u2014 trap deactivated \u2014");
    }
  });
  function log(message) {
    const line = document.createElement("li");
    line.textContent = message;
    logEl.prepend(line);
    while (logEl.children.length > 24) {
      logEl.removeChild(logEl.lastChild);
    }
  }
  function describeNode(node) {
    if (!node) return "(nothing)";
    if (node.id) return `#${node.id}`;
    const text = (node.textContent || "").trim().replace(/\s+/g, " ");
    return text ? `"${text.slice(0, 28)}"` : node.tagName.toLowerCase();
  }
  document.addEventListener("focusin", (event) => {
    const path = typeof event.composedPath === "function" ? event.composedPath() : [];
    const inside = path.includes(panelA) || path.includes(panelB);
    if (!inside) {
      return;
    }
    const target = path[0] || event.target;
    const tabIndex = typeof target.getAttribute === "function" ? target.getAttribute("tabindex") : null;
    log(
      `focus \u2192 ${describeNode(target)}${tabIndex !== null ? ` [tabindex=${tabIndex}]` : ""}`
    );
  });
  document.getElementById("activate-trap").addEventListener("click", () => {
    trap.activate();
  });
  document.getElementById("deactivate-trap").addEventListener("click", () => {
    trap.deactivate({ returnFocus: false });
  });
  document.getElementById("rearrange-slots").addEventListener("click", () => {
    const slot1 = document.getElementById("slot-1");
    const slot2 = document.getElementById("slot-2");
    const slot1NowA = slot1.getAttribute("slot") === "slot-a";
    slot1.setAttribute("slot", slot1NowA ? "slot-b" : "slot-a");
    slot2.setAttribute(
      "slot",
      slot2.getAttribute("slot") === "slot-a" ? "slot-b" : "slot-a"
    );
    log("slots rearranged \u2014 next Tab uses the new combined tree order");
  });
  var panelsSnapshot = [panelA.innerHTML, panelB.innerHTML];
  document.getElementById("remove-candidates").addEventListener("click", () => {
    panelA.innerHTML = "";
    panelB.innerHTML = "";
    log("all candidates removed \u2014 navigation round sees an empty set");
  });
  document.getElementById("restore-candidates").addEventListener("click", () => {
    panelA.innerHTML = panelsSnapshot[0];
    panelB.innerHTML = panelsSnapshot[1];
    log("candidates restored \u2014 navigation recomputes the effective set");
  });
  document.getElementById("bump-tabindex").addEventListener("click", (event) => {
    const button = document.getElementById("a-default");
    const current = button.getAttribute("tabindex");
    if (current === null) {
      button.setAttribute("tabindex", "5");
      event.currentTarget.textContent = "reset #a-default tabindex";
      log("#a-default changed to tabindex=5 \u2014 it now leads the positive group");
    } else {
      button.removeAttribute("tabindex");
      event.currentTarget.textContent = "give #a-default tabindex=5";
      log("#a-default tabindex removed \u2014 back in the tabindex=0 group");
    }
  });
})();
/*! Bundled license information:

tabbable/dist/index.esm.js:
  (*!
  * tabbable 6.5.2
  * @license MIT, https://github.com/focus-trap/tabbable/blob/master/LICENSE
  *)
*/
