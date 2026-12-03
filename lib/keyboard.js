import { Locale } from './locale';
import { KeyCombo } from './key-combo';


export class Keyboard {
  constructor(targetWindow, targetElement, targetPlatform, targetUserAgent) {
    this._locale               = null;
    this._currentContext       = 'global';
    this._contexts             = {};
    this._contextStack         = [];
    this._listeners            = [];
    this._appliedListeners     = [];
    this._locales              = {};
    this._targetElement        = null;
    this._targetWindow         = null;
    this._targetPlatform       = '';
    this._targetUserAgent      = '';
    this._isModernBrowser      = false;
    this._targetKeyDownBinding = null;
    this._targetKeyUpBinding   = null;
    this._targetResetBinding   = null;
    this._compositionStartBinding = null;
    this._compositionEndBinding   = null;
    this._paused               = false;
    this._composing            = false;
    this._isolatedKeyCodes     = new Set();
    this._pressedKeyCodes      = [];
    this._generation           = 0;

    this._contexts.global = {
      name: 'global',
      listeners: this._listeners,
      targetWindow,
      targetElement,
      targetPlatform,
      targetUserAgent
    };
    this._contextStack.push('global');

    this.watch(
      targetWindow,
      targetElement,
      targetPlatform,
      targetUserAgent
    );
  }

  setLocale(localeName, localeBuilder) {
    let locale = null;
    if (typeof localeName === 'string') {

      if (localeBuilder) {
        locale = new Locale(localeName);
        localeBuilder(locale, this._targetPlatform, this._targetUserAgent);
      } else {
        locale = this._locales[localeName] || null;
      }
    } else {
      locale     = localeName;
      localeName = locale._localeName;
    }

    this._locale              = locale;
    this._locales[localeName] = locale;
    if (locale) {
      this._locale.pressedKeys = locale.pressedKeys;
    }

    return this;
  }

  getLocale(localName) {
    localName || (localName = this._locale.localeName);
    return this._locales[localName] || null;
  }

  bind(keyComboStr, pressHandler, releaseHandler, preventRepeatByDefault) {
    if (keyComboStr === null || typeof keyComboStr === 'function') {
      preventRepeatByDefault = releaseHandler;
      releaseHandler         = pressHandler;
      pressHandler           = keyComboStr;
      keyComboStr            = null;
    }

    if (
      keyComboStr &&
      typeof keyComboStr === 'object' &&
      typeof keyComboStr.length === 'number'
    ) {
      for (let i = 0; i < keyComboStr.length; i += 1) {
        this.bind(keyComboStr[i], pressHandler, releaseHandler, preventRepeatByDefault);
      }
      return this;
    }

    this._listeners.push({
      keyCombo              : keyComboStr ? new KeyCombo(keyComboStr) : null,
      pressHandler          : pressHandler           || null,
      releaseHandler        : releaseHandler         || null,
      preventRepeat         : false,
      preventRepeatByDefault: preventRepeatByDefault || false,
      executingHandler      : false,
      bound                 : true
    });

    return this;
  }

  addListener(keyComboStr, pressHandler, releaseHandler, preventRepeatByDefault) {
    return this.bind(keyComboStr, pressHandler, releaseHandler, preventRepeatByDefault);
  }

  on(keyComboStr, pressHandler, releaseHandler, preventRepeatByDefault) {
    return this.bind(keyComboStr, pressHandler, releaseHandler, preventRepeatByDefault);
  }

  bindPress(keyComboStr, pressHandler, preventRepeatByDefault) {
    return this.bind(keyComboStr, pressHandler, null, preventRepeatByDefault);
  }

  bindRelease(keyComboStr, releaseHandler) {
    return this.bind(keyComboStr, null, releaseHandler);
  }

  unbind(keyComboStr, pressHandler, releaseHandler) {
    if (keyComboStr === null || typeof keyComboStr === 'function') {
      releaseHandler = pressHandler;
      pressHandler   = keyComboStr;
      keyComboStr = null;
    }

    if (
      keyComboStr &&
      typeof keyComboStr === 'object' &&
      typeof keyComboStr.length === 'number'
    ) {
      for (let i = 0; i < keyComboStr.length; i += 1) {
        this.unbind(keyComboStr[i], pressHandler, releaseHandler);
      }
      return this;
    }

    for (let i = 0; i < this._listeners.length; i += 1) {
      const listener = this._listeners[i];

      const comboMatches          = !keyComboStr && !listener.keyCombo ||
                                  listener.keyCombo && listener.keyCombo.isEqual(keyComboStr);
      const pressHandlerMatches   = !pressHandler && !releaseHandler ||
                                  !pressHandler && !listener.pressHandler ||
                                  pressHandler === listener.pressHandler;
      const releaseHandlerMatches = !pressHandler && !releaseHandler ||
                                  !releaseHandler && !listener.releaseHandler ||
                                  releaseHandler === listener.releaseHandler;

      if (comboMatches && pressHandlerMatches && releaseHandlerMatches) {
        this._listeners.splice(i, 1);
        i -= 1;
        listener.bound = false;
        this._revokeActivation(listener);
      }
    }

    return this;
  }

  removeListener(keyComboStr, pressHandler, releaseHandler) {
    return this.unbind(keyComboStr, pressHandler, releaseHandler);
  }

  off(keyComboStr, pressHandler, releaseHandler) {
    return this.unbind(keyComboStr, pressHandler, releaseHandler);
  }

  // Reset the runtime context stack so the named context is the only frame
  // above the always-present global fallback. Activations and pressed keys are
  // left untouched; only a real keyup can end an active binding.
  setContext(contextName) {
    const context = this._ensureContext(contextName);

    this._contextStack.length = 0;
    this._contextStack.push('global');
    if (contextName !== 'global') {
      this._contextStack.push(contextName);
    }

    this._currentContext = contextName;
    this._listeners      = context.listeners;

    return this;
  }

  getContext() {
    return this._currentContext;
  }

  getContextStack() {
    return this._contextStack.slice(0);
  }

  // Push a context frame on top of the runtime stack. Throws if a context
  // with the same name is already active; nothing is changed on failure.
  pushContext(contextName) {
    if (this._contextStack.indexOf(contextName) !== -1) {
      throw new Error('Context "' + contextName + '" is already active on the context stack.');
    }

    const context = this._ensureContext(contextName);

    this._contextStack.push(contextName);
    this._currentContext = contextName;
    this._listeners      = context.listeners;

    return this;
  }

  // Pop the top context frame. global can never be removed; throws without
  // changing state when only the global frame remains.
  popContext() {
    if (this._contextStack.length <= 1) {
      throw new Error('Cannot pop the global context from the bottom of the context stack.');
    }

    this._contextStack.pop();
    const contextName    = this._contextStack[this._contextStack.length - 1];
    this._currentContext = contextName;
    this._listeners      = this._contexts[contextName].listeners;

    return this;
  }

  // Registration-only context switch. The runtime stack, in-flight activations
  // and DOM watch target are untouched; binds made inside the callback land in
  // the named context and the registration target is restored afterwards.
  withContext(contextName, callback) {
    const registrationListeners = this._listeners;
    const context               = this._ensureContext(contextName);

    this._listeners = context.listeners;
    try {
      callback();
    } finally {
      this._listeners = registrationListeners;
    }

    return this;
  }

  watch(targetWindow, targetElement, targetPlatform, targetUserAgent) {
    this.stop();

    const win = typeof globalThis !== 'undefined' ? globalThis :
                typeof global !== 'undefined' ? global :
                typeof window !== 'undefined' ? window :
                {};

    if (!targetWindow) {
      if (!win.addEventListener && !win.attachEvent) {
        // This was added so when using things like JSDOM watch can be used to configure watch
        // for the global namespace manually.
        if (this._currentContext === 'global') {
          return
        }
        throw new Error('Cannot find window functions addEventListener or attachEvent.');
      }
      targetWindow = win;
    }

    // Handle element bindings where a target window is not passed
    if (typeof targetWindow.nodeType === 'number') {
      targetUserAgent = targetPlatform;
      targetPlatform  = targetElement;
      targetElement   = targetWindow;
      targetWindow    = win;
    }

    if (!targetWindow.addEventListener && !targetWindow.attachEvent) {
      throw new Error('Cannot find addEventListener or attachEvent methods on targetWindow.');
    }

    this._isModernBrowser = !!targetWindow.addEventListener;

    const userAgent = targetWindow.navigator && targetWindow.navigator.userAgent || '';
    const platform  = targetWindow.navigator && targetWindow.navigator.platform  || '';

    targetElement   && targetElement   !== null || (targetElement   = targetWindow.document);
    targetPlatform  && targetPlatform  !== null || (targetPlatform  = platform);
    targetUserAgent && targetUserAgent !== null || (targetUserAgent = userAgent);

    this._targetKeyDownBinding = (event) => {
      this._onKeyDown(event, platform);
    };
    this._targetKeyUpBinding = (event) => {
      this._onKeyUp(event);
    };
    this._targetResetBinding = (event) => {
      this._resetForFocusLoss(event);
    };
    this._compositionStartBinding = () => {
      this._onCompositionStart();
    };
    this._compositionEndBinding = () => {
      this._onCompositionEnd();
    };

    this._bindEvent(targetElement, 'keydown', this._targetKeyDownBinding);
    this._bindEvent(targetElement, 'keyup',   this._targetKeyUpBinding);
    this._bindEvent(targetElement, 'compositionstart', this._compositionStartBinding);
    this._bindEvent(targetElement, 'compositionend',   this._compositionEndBinding);
    this._bindEvent(targetWindow,  'focus',   this._targetResetBinding);
    this._bindEvent(targetWindow,  'blur',    this._targetResetBinding);

    this._targetElement   = targetElement;
    this._targetWindow    = targetWindow;
    this._targetPlatform  = targetPlatform;
    this._targetUserAgent = targetUserAgent;

    const currentContext           = this._contexts[this._currentContext];
    currentContext.targetWindow    = this._targetWindow;
    currentContext.targetElement   = this._targetElement;
    currentContext.targetPlatform  = this._targetPlatform;
    currentContext.targetUserAgent = this._targetUserAgent;

    return this;
  }

  stop() {
    if (!this._targetElement || !this._targetWindow) { return; }

    this._unbindEvent(this._targetElement, 'keydown', this._targetKeyDownBinding);
    this._unbindEvent(this._targetElement, 'keyup',   this._targetKeyUpBinding);
    this._unbindEvent(this._targetElement, 'compositionstart', this._compositionStartBinding);
    this._unbindEvent(this._targetElement, 'compositionend',   this._compositionEndBinding);
    this._unbindEvent(this._targetWindow,  'focus',   this._targetResetBinding);
    this._unbindEvent(this._targetWindow,  'blur',    this._targetResetBinding);

    this._targetWindow  = null;
    this._targetElement = null;

    this._clearTransientState();

    return this;
  }

  pressKey(keyCode, event, isPhysicalRepeat) {
    if (this._paused) { return this; }
    if (!this._locale) { throw new Error('Locale not set'); }

    this._locale.pressKey(keyCode);
    this._applyBindings(event, isPhysicalRepeat);

    return this;
  }

  releaseKey(keyCode, event) {
    if (this._paused) { return this; }
    if (!this._locale) { throw new Error('Locale not set'); }

    this._locale.releaseKey(keyCode);
    this._clearBindings(event);

    return this;
  }

  releaseAllKeys(event) {
    if (this._paused) { return this; }
    if (!this._locale) { throw new Error('Locale not set'); }

    this._locale.pressedKeys.length = 0;
    this._clearBindings(event);

    return this;
  }

  pause() {
    if (this._paused) { return this; }
    if (this._locale) {
      this.releaseAllKeys();
      this._clearTransientState();
    }
    this._paused = true;

    return this;
  }

  resume() {
    this._paused = false;

    return this;
  }

  reset() {
    this.releaseAllKeys();
    this._clearTransientState();
    this._listeners.length = 0;

    return this;
  }

  _ensureContext(contextName) {
    let context = this._contexts[contextName];
    if (!context) {
      const globalContext = this._contexts.global;
      context = this._contexts[contextName] = {
        name: contextName,
        listeners      : [],
        targetWindow   : globalContext.targetWindow,
        targetElement  : globalContext.targetElement,
        targetPlatform : globalContext.targetPlatform,
        targetUserAgent: globalContext.targetUserAgent
      };
    }
    return context;
  }

  // Remove an activation directly, without invoking its releaseHandler.
  _revokeActivation(listener) {
    const appliedIndex = this._appliedListeners.indexOf(listener);
    if (appliedIndex !== -1) {
      this._appliedListeners.splice(appliedIndex, 1);
    }
    listener.preventRepeat    = false;
    listener.executingHandler = false;
  }

  // Drop every in-flight activation without faking key releases, and reset all
  // composition quarantine / physical key tracking / locale macro state.
  _clearTransientState() {
    this._generation += 1;

    for (let i = 0; i < this._appliedListeners.length; i += 1) {
      const listener = this._appliedListeners[i];
      listener.preventRepeat    = false;
      listener.executingHandler = false;
    }
    this._appliedListeners.length = 0;

    this._isolatedKeyCodes.clear();
    this._pressedKeyCodes.length = 0;
    this._composing = false;

    if (this._locale) {
      this._locale.pressedKeys.length = 0;
      this._locale.activeTargetKeys.length = 0;
      this._locale._appliedMacros.length = 0;
    }
  }

  _resetForFocusLoss(event) {
    if (this._paused) { return; }
    if (!this._locale) { throw new Error('Locale not set'); }

    // Focus loss means further keyups may never arrive; fire the normal
    // release handlers once, then forget all physical-key state.
    this.releaseAllKeys(event);
    this._isolatedKeyCodes.clear();
    this._pressedKeyCodes.length = 0;
    this._composing = false;
    if (this._locale) {
      this._locale.activeTargetKeys.length = 0;
      this._locale._appliedMacros.length = 0;
    }
  }

  _onKeyDown(event, platform) {
    if (this._paused) { return; }
    const keyCode = event.keyCode;

    // 229 means the IME is still processing the keystroke (including the
    // trailing 229 some browsers send right after compositionend). It can
    // never activate a command and must not re-arm the composition state.
    if (keyCode === 229) {
      return;
    }

    // IME composition events, including standalone isComposing events that
    // arrive without a preceding compositionstart. Keys belonging to the IME
    // are quarantined individually until their real keyup.
    if (event.isComposing) {
      this._composing = true;
      if (keyCode) { this._isolatePhysicalKey(keyCode); }
      return;
    }

    // Defensive cover for the compositionstart -> compositionend window when a
    // browser dispatches a keydown without the isComposing flag.
    if (this._composing) {
      if (keyCode) { this._isolatePhysicalKey(keyCode); }
      return;
    }

    // Keys still physically held from a composition stay quarantined until
    // their real keyup arrives, so they cannot feed macros, combos or repeats.
    if (keyCode && this._isolatedKeyCodes.has(keyCode)) {
      return;
    }

    // A keydown for an already-held key is an auto repeat. It may re-evaluate
    // bindings already active, but must never let a newly focused layer
    // inherit a combo that was fully held before it gained focus.
    const isPhysicalRepeat = keyCode && this._pressedKeyCodes.indexOf(keyCode) !== -1;

    if (keyCode && !isPhysicalRepeat) {
      this._pressedKeyCodes.push(keyCode);
    }

    this.pressKey(keyCode, event, isPhysicalRepeat);
    this._handleCommandBug(event, platform);
  }

  _onKeyUp(event) {
    if (this._paused) { return; }
    const keyCode = event.keyCode;

    // Absorb keyups for quarantined keys: they lift the quarantine but never
    // reach the Locale, which never saw the corresponding presses. A
    // non-composing keyup also closes a composition session that never sent a
    // compositionend (a lone isComposing keydown, for example).
    if (keyCode && this._isolatedKeyCodes.has(keyCode)) {
      this._isolatedKeyCodes.delete(keyCode);
      this._forgetPhysicalKey(keyCode);
      if (!event.isComposing && this._isolatedKeyCodes.size === 0) {
        this._composing = false;
      }
      return;
    }

    // Defensive: keyups belonging to an active composition are absorbed too.
    if (this._composing || event.isComposing || keyCode === 229) {
      if (keyCode) { this._forgetPhysicalKey(keyCode); }
      if (!event.isComposing && this._isolatedKeyCodes.size === 0) {
        this._composing = false;
      }
      return;
    }

    if (keyCode) { this._forgetPhysicalKey(keyCode); }

    this.releaseKey(keyCode, event);
  }

  _onCompositionStart() {
    // Snapshot the physically held keys first: clearing transient state empties
    // the tracking arrays, and the IME quarantine must outlive that reset.
    const heldKeyCodes = this._pressedKeyCodes.slice(0);

    // Active commands are cancelled outright; their releaseHandlers are not
    // invoked because this is an IME state change, not a physical keyup.
    this._clearTransientState();

    this._composing = true;
    for (let i = 0; i < heldKeyCodes.length; i += 1) {
      this._isolatedKeyCodes.add(heldKeyCodes[i]);
      this._pressedKeyCodes.push(heldKeyCodes[i]);
    }
  }

  _onCompositionEnd() {
    // Quarantine is intentionally retained per key until each real keyup.
    this._composing = false;
  }

  _isolatePhysicalKey(keyCode) {
    if (this._pressedKeyCodes.indexOf(keyCode) === -1) {
      this._pressedKeyCodes.push(keyCode);
    }
    this._isolatedKeyCodes.add(keyCode);
  }

  _forgetPhysicalKey(keyCode) {
    const index = this._pressedKeyCodes.indexOf(keyCode);
    if (index !== -1) {
      this._pressedKeyCodes.splice(index, 1);
    }
  }

  _bindEvent(targetElement, eventName, handler) {
    return this._isModernBrowser ?
      targetElement.addEventListener(eventName, handler, false) :
      targetElement.attachEvent('on' + eventName, handler);
  }

  _unbindEvent(targetElement, eventName, handler) {
    return this._isModernBrowser ?
      targetElement.removeEventListener(eventName, handler, false) :
      targetElement.detachEvent('on' + eventName, handler);
  }

  // Build the combo groups visible through the current stack. Frames are
  // walked bottom to top; the highest frame containing a given KeyCombo owns
  // the whole group and shadows every lower frame for that combo, including
  // release-only bindings. Combo identity is structural (KeyCombo.isEqual),
  // never source-string identity.
  _getGroupedListeners() {
    const frames = this._contextStack.map(
      (contextName) => this._contexts[contextName].listeners
    );
    const groups = [];

    for (let frameIndex = 0; frameIndex < frames.length; frameIndex += 1) {
      const frameListeners = frames[frameIndex];

      for (let i = 0; i < frameListeners.length; i += 1) {
        const listener = frameListeners[i];
        let group = null;

        for (let j = 0; j < groups.length; j += 1) {
          const groupCombo = groups[j].keyCombo;
          if (
            groupCombo === null && listener.keyCombo === null ||
            groupCombo !== null && listener.keyCombo !== null &&
              groupCombo.isEqual(listener.keyCombo)
          ) {
            group = groups[j];
            break;
          }
        }

        if (!group) {
          group = {
            keyCombo : listener.keyCombo,
            frame    : frameIndex,
            listeners: []
          };
          groups.push(group);
        }

        if (group.frame === frameIndex) {
          group.listeners.push(listener);
        } else {
          // A higher frame shadows the lower frame's listeners for this combo.
          group.frame     = frameIndex;
          group.listeners = [listener];
        }
      }
    }

    groups.sort(
      (a, b) =>
        (b.keyCombo ? b.keyCombo.keyNames.length : 0) -
        (a.keyCombo ? a.keyCombo.keyNames.length : 0)
    );

    return groups.map((group) => group.listeners);
  }

  _applyBindings(event, isPhysicalRepeat) {
    let preventRepeat = false;

    event || (event = {});
    event.preventRepeat = () => { preventRepeat = true; };
    event.pressedKeys   = this._locale.pressedKeys.slice(0);

    const activeTargetKeys = this._locale.activeTargetKeys;
    const pressedKeys      = this._locale.pressedKeys.slice(0);
    const listenerGroups   = this._getGroupedListeners();
    const generation       = this._generation;

    for (let i = 0; i < listenerGroups.length; i += 1) {
      const listeners = listenerGroups[i];
      const keyCombo  = listeners[0].keyCombo;

      if (
        keyCombo === null ||
        keyCombo.check(pressedKeys) &&
        activeTargetKeys.some(k => keyCombo.keyNames.includes(k))
      ) {
        // Snapshot the selected same-layer listeners: callbacks may unbind
        // themselves, push/pop contexts or stop the keyboard, but the current
        // physical input must never fall through to a lower frame or skip the
        // remaining listeners already selected for this frame.
        const selectedListeners = listeners.slice(0);

        for (let j = 0; j < selectedListeners.length; j += 1) {
          const listener = selectedListeners[j];

          if (!listener.bound) { continue; }

          // Auto-repeat keydowns can only revisit activations that already
          // exist; a layer gaining focus mid-hold never inherits the combo.
          if (isPhysicalRepeat && this._appliedListeners.indexOf(listener) === -1) {
            continue;
          }

          if (!listener.executingHandler && listener.pressHandler && !listener.preventRepeat) {
            listener.executingHandler = true;
            listener.pressHandler.call(this, event);
            listener.executingHandler = false;

            if (preventRepeat || listener.preventRepeatByDefault) {
              listener.preventRepeat = true;
              preventRepeat          = false;
            }
          }

          if (
            listener.bound &&
            generation === this._generation &&
            this._appliedListeners.indexOf(listener) === -1
          ) {
            this._appliedListeners.push(listener);
          }
        }

        if (keyCombo) {
          for (let j = 0; j < keyCombo.keyNames.length; j += 1) {
            const index = pressedKeys.indexOf(keyCombo.keyNames[j]);
            if (index !== -1) {
              pressedKeys.splice(index, 1);
              j -= 1;
            }
          }
        }
      }
    }
  }

  _clearBindings(event) {
    event || (event = {});
    event.pressedKeys = this._locale.pressedKeys.slice(0);

    // Snapshot because release callbacks may unbind listeners or move the
    // context stack; an activation revoked mid-loop must not be released into.
    const appliedSnapshot = this._appliedListeners.slice(0);

    for (let i = 0; i < appliedSnapshot.length; i += 1) {
      const listener = appliedSnapshot[i];
      if (this._appliedListeners.indexOf(listener) === -1) { continue; }

      const keyCombo = listener.keyCombo;
      if (keyCombo === null || !keyCombo.check(this._locale.pressedKeys)) {
        listener.preventRepeat = false;
        if (keyCombo !== null || event.pressedKeys.length === 0) {
          const appliedIndex = this._appliedListeners.indexOf(listener);
          if (appliedIndex !== -1) {
            this._appliedListeners.splice(appliedIndex, 1);
          }
        }
        if (!listener.executingHandler && listener.releaseHandler) {
          listener.executingHandler = true;
          listener.releaseHandler.call(this, event);
          listener.executingHandler = false;
        }
      }
    }
  }

  _handleCommandBug(event, platform) {
    // On Mac when the command key is kept pressed, keyup is not triggered for any other key.
    // In this case force a keyup for non-modifier keys directly after the keypress.
    const modifierKeys = ["shift", "ctrl", "alt", "capslock", "tab", "command"];
    if (platform.match("Mac") && this._locale.pressedKeys.includes("command") &&
        !modifierKeys.includes(this._locale.getKeyNames(event.keyCode)[0])) {
      this._onKeyUp(event);
    }
  }
}
