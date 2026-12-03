'use strict';

var emitter = require('contra/emitter');
var crossvent = require('crossvent');
var classes = require('./classes');
var doc = document;
var documentElement = doc.documentElement;

function dragula (initialContainers, options) {
  var len = arguments.length;
  if (len === 1 && Array.isArray(initialContainers) === false) {
    options = initialContainers;
    initialContainers = [];
  }
  var _mirror; // mirror image
  var _source; // source container
  var _item; // item being dragged
  var _offsetX; // reference x
  var _offsetY; // reference y
  var _moveX; // reference move x
  var _moveY; // reference move y
  var _initialSibling; // reference sibling when grabbed
  var _currentSibling; // reference sibling now
  var _copy; // item used for copying
  var _renderTimer; // timer for setTimeout renderMirrorImage
  var _lastDropTarget = null; // last container item was over
  var _grabbed; // holds mousedown context until first mousemove
  var _pendingOps = []; // pending asynchronous drop approvals, oldest first
  var _pendingSeq = 0; // monotonic id source for pending operations
  var _pendingObserver = null; // MutationObserver watching containers being replaced

  var o = options || {};
  if (o.moves === void 0) { o.moves = always; }
  if (o.accepts === void 0) { o.accepts = always; }
  if (o.invalid === void 0) { o.invalid = invalidTarget; }
  if (o.containers === void 0) { o.containers = initialContainers || []; }
  if (o.isContainer === void 0) { o.isContainer = never; }
  if (o.copy === void 0) { o.copy = false; }
  if (o.copySortSource === void 0) { o.copySortSource = false; }
  if (o.revertOnSpill === void 0) { o.revertOnSpill = false; }
  if (o.removeOnSpill === void 0) { o.removeOnSpill = false; }
  if (o.direction === void 0) { o.direction = 'vertical'; }
  if (o.ignoreInputTextSelection === void 0) { o.ignoreInputTextSelection = true; }
  if (o.mirrorContainer === void 0) { o.mirrorContainer = doc.body; }
  if (typeof o.approve !== 'function') {
    // `approve` is the canonical async landing-approval hook. The other
    // names are accepted as aliases.
    o.approve = typeof o.asyncAccepts === 'function' ? o.asyncAccepts
      : typeof o.acceptAsync === 'function' ? o.acceptAsync
      : typeof o.onApprove === 'function' ? o.onApprove
      : typeof o.approval === 'function' ? o.approval : null;
  }
  if (o.pendingClass === void 0) { o.pendingClass = 'gu-pending'; }

  var drake = emitter({
    containers: o.containers,
    start: manualStart,
    end: end,
    cancel: cancel,
    remove: remove,
    destroy: destroy,
    canMove: canMove,
    cancelPending: cancelPending,
    getPending: getPendingOps,
    pending: _pendingOps,
    dragging: false
  });

  if (o.removeOnSpill === true) {
    drake.on('over', spillOver).on('out', spillOut);
  }

  events();

  return drake;

  function isContainer (el) {
    return drake.containers.indexOf(el) !== -1 || o.isContainer(el);
  }

  function events (remove) {
    var op = remove ? 'remove' : 'add';
    touchy(documentElement, op, 'mousedown', grab);
    touchy(documentElement, op, 'mouseup', release);
  }

  function eventualMovements (remove) {
    var op = remove ? 'remove' : 'add';
    touchy(documentElement, op, 'mousemove', startBecauseMouseMoved);
  }

  function movements (remove) {
    var op = remove ? 'remove' : 'add';
    crossvent[op](documentElement, 'selectstart', preventGrabbed); // IE8
    crossvent[op](documentElement, 'click', preventGrabbed);
  }

  function destroy () {
    events(true);
    release({});
    cancelAllPending('destroy');
    stopPendingObserver();
  }

  function preventGrabbed (e) {
    if (_grabbed) {
      e.preventDefault();
    }
  }

  function grab (e) {
    _moveX = e.clientX;
    _moveY = e.clientY;

    var ignore = whichMouseButton(e) !== 1 || e.metaKey || e.ctrlKey;
    if (ignore) {
      return; // we only care about honest-to-god left clicks and touch events
    }
    var item = e.target;
    var context = canStart(item);
    if (!context) {
      return;
    }
    _grabbed = context;
    eventualMovements();
    if (e.type === 'mousedown') {
      if (isInput(item)) { // see also: https://github.com/bevacqua/dragula/issues/208
        item.focus(); // fixes https://github.com/bevacqua/dragula/issues/176
      } else {
        e.preventDefault(); // fixes https://github.com/bevacqua/dragula/issues/155
      }
    }
  }

  function startBecauseMouseMoved (e) {
    if (!_grabbed) {
      return;
    }
    if (whichMouseButton(e) === 0) {
      release({});
      return; // when text is selected on an input and then dragged, mouseup doesn't fire. this is our only hope
    }

    // truthy check fixes #239, equality fixes #207, fixes #501
    if ((e.clientX !== void 0 && Math.abs(e.clientX - _moveX) <= (o.slideFactorX || 0)) &&
      (e.clientY !== void 0 && Math.abs(e.clientY - _moveY) <= (o.slideFactorY || 0))) {
      return;
    }

    if (o.ignoreInputTextSelection) {
      var clientX = getCoord('clientX', e) || 0;
      var clientY = getCoord('clientY', e) || 0;
      var elementBehindCursor = doc.elementFromPoint(clientX, clientY);
      if (isInput(elementBehindCursor)) {
        return;
      }
    }

    var grabbed = _grabbed; // call to end() unsets _grabbed
    eventualMovements(true);
    movements();
    end();
    start(grabbed);

    var offset = getOffset(_item);
    _offsetX = getCoord('pageX', e) - offset.left;
    _offsetY = getCoord('pageY', e) - offset.top;

    classes.add(_copy || _item, 'gu-transit');
    renderMirrorImage();
    drag(e);
  }

  function canStart (item) {
    if (drake.dragging && _mirror) {
      return;
    }
    if (isContainer(item)) {
      return; // don't drag container itself
    }
    var handle = item;
    while (getParent(item) && isContainer(getParent(item)) === false) {
      if (o.invalid(item, handle)) {
        return;
      }
      item = getParent(item); // drag target should be a top element
      if (!item) {
        return;
      }
    }
    var source = getParent(item);
    if (!source) {
      return;
    }
    if (o.invalid(item, handle)) {
      return;
    }

    var movable = o.moves(item, source, handle, nextEl(item));
    if (!movable) {
      return;
    }

    return {
      item: item,
      source: source
    };
  }

  function canMove (item) {
    return !!canStart(item);
  }

  function manualStart (item) {
    var context = canStart(item);
    if (context) {
      start(context);
    }
  }

  function start (context) {
    if (isCopy(context.item, context.source)) {
      _copy = context.item.cloneNode(true);
      drake.emit('cloned', _copy, context.item, 'copy');
    }

    _source = context.source;
    _item = context.item;
    _initialSibling = _currentSibling = nextEl(context.item);

    drake.dragging = true;
    drake.emit('drag', _item, _source);
  }

  function invalidTarget () {
    return false;
  }

  function end () {
    if (!drake.dragging) {
      return;
    }
    var item = _copy || _item;
    drop(item, getParent(item));
  }

  function ungrab () {
    _grabbed = false;
    eventualMovements(true);
    movements(true);
  }

  function release (e) {
    ungrab();

    if (!drake.dragging) {
      return;
    }
    var item = _copy || _item;
    var clientX = getCoord('clientX', e) || 0;
    var clientY = getCoord('clientY', e) || 0;
    var elementBehindCursor = getElementBehindPoint(_mirror, clientX, clientY);
    var dropTarget = findDropTarget(elementBehindCursor, clientX, clientY);
    if (dropTarget && ((_copy && o.copySortSource) || (!_copy || dropTarget !== _source))) {
      drop(item, dropTarget);
    } else if (o.removeOnSpill) {
      remove();
    } else {
      cancel();
    }
  }

  function drop (item, target) {
    var parent = getParent(item);
    if (_copy && o.copySortSource && target === _source) {
      parent.removeChild(_item);
    }
    if (isInitialPlacement(target)) {
      drake.emit('cancel', item, _source, _source);
      cleanup();
      return;
    }
    if (o.approve) {
      // Async landing approval: leave the dropped node in place as the
      // pending placeholder, end the gesture so another drag can start,
      // and only emit the successful `drop` once the Promise accepts.
      beginPendingApproval(item, target);
      cleanup();
      return;
    }
    drake.emit('drop', item, target, _source, _currentSibling);
    cleanup();
  }

  function remove () {
    if (!drake.dragging) {
      return;
    }
    var item = _copy || _item;
    var parent = getParent(item);
    if (parent) {
      parent.removeChild(item);
    }
    drake.emit(_copy ? 'cancel' : 'remove', item, parent, _source);
    cleanup();
  }

  function cancel (revert) {
    if (!drake.dragging) {
      // No gesture in flight: an explicit cancel targets the most recent
      // pending approval. Use `drake.cancelPending(idOrOp)` to target a
      // specific operation when several approvals are in flight.
      var latest = _pendingOps[_pendingOps.length - 1];
      if (latest) {
        cancelPending(latest, 'cancel');
      }
      return;
    }
    var reverts = arguments.length > 0 ? revert : o.revertOnSpill;
    var item = _copy || _item;
    var parent = getParent(item);
    var initial = isInitialPlacement(parent);
    if (initial === false && reverts) {
      if (_copy) {
        if (parent) {
          parent.removeChild(_copy);
        }
      } else {
        _source.insertBefore(item, _initialSibling);
      }
    }
    if (initial || reverts) {
      drake.emit('cancel', item, _source, _source);
    } else {
      drake.emit('drop', item, parent, _source, _currentSibling);
    }
    cleanup();
  }

  function cleanup () {
    var item = _copy || _item;
    ungrab();
    removeMirrorImage();
    if (item) {
      classes.rm(item, 'gu-transit');
    }
    if (_renderTimer) {
      clearTimeout(_renderTimer);
    }
    drake.dragging = false;
    if (_lastDropTarget) {
      drake.emit('out', item, _lastDropTarget, _source);
    }
    drake.emit('dragend', item);
    _source = _item = _copy = _initialSibling = _currentSibling = _renderTimer = _lastDropTarget = null;
  }

  // ------------------------------------------------------------------
  // Asynchronous landing approval
  //
  // When an `approve` hook is configured, a drop that would normally emit
  // `drop` is instead parked as a pending operation: the dropped node is
  // left in its target at the previewed position and tagged with
  // `o.pendingClass` (default `gu-pending`) as the confirmation
  // placeholder. The gesture itself is fully cleaned up (mirror removed,
  // `drake.dragging` set back to `false`) before the Promise settles, so
  // several approvals can overlap and the user can drag another template
  // while earlier ones are still waiting.
  //
  // Every pending operation has a stable handle (`op`) carrying `id` and
  // its current `state`. Each operation settles exactly once: a resolved
  // acceptance commits the placeholder in place and emits the standard
  // `drop`; rejection, target loss, explicit cancellation and `destroy`
  // only remove that operation's own placeholder.
  // ------------------------------------------------------------------

  function createPendingOp (item, target, source, sibling) {
    var op = {
      id: 'dragula-pending-' + (++_pendingSeq),
      el: item,
      placeholder: item,
      target: target,
      source: source,
      sibling: sibling, // reference captured at drop time; diagnostic only
      state: 'pending', // pending | approved | rejected | canceled | lost | destroyed
      reason: null,
      error: null,
      settled: false,
      cancel: function (reason) {
        return cancelPending(op, reason || 'cancel');
      }
    };
    _pendingOps.push(op);
    return op;
  }

  function getPendingOps () {
    return _pendingOps.slice();
  }

  function resolvePendingOp (idOrOp) {
    if (!idOrOp) {
      return null;
    }
    if (typeof idOrOp === 'object') {
      for (var i = 0; i < _pendingOps.length; i++) {
        if (_pendingOps[i] === idOrOp) {
          return _pendingOps[i];
        }
      }
      // Handles of already settled operations stay usable so `op.cancel()`
      // and repeated `cancelPending(op)` calls become harmless no-ops.
      if (idOrOp.settled === true) {
        return idOrOp;
      }
      return null;
    }
    var id = String(idOrOp);
    for (var j = 0; j < _pendingOps.length; j++) {
      if (_pendingOps[j].id === id) {
        return _pendingOps[j];
      }
    }
    return null;
  }

  function cancelPending (idOrOp, reason) {
    var op = resolvePendingOp(idOrOp);
    if (!op) {
      return false;
    }
    return settlePendingOp(op, 'canceled', reason || 'cancel');
  }

  function cancelAllPending (reason) {
    var ops = _pendingOps.slice();
    for (var i = 0; i < ops.length; i++) {
      settlePendingOp(ops[i], 'destroyed', reason || 'destroy');
    }
  }

  function beginPendingApproval (item, target) {
    var op = createPendingOp(item, target, _source, _currentSibling);
    classes.add(item, o.pendingClass);
    // The canonical `pending` event is how an application identifies a
    // waiting drag: its fifth argument is the operation handle. The extra
    // alias events carry the same arguments for integrations that use a
    // different vocabulary.
    drake.emit('pending', item, target, op.source, op.sibling, op);
    drake.emit('dropPending', item, target, op.source, op.sibling, op);
    drake.emit('pendingDrop', item, target, op.source, op.sibling, op);
    drake.emit('approval', item, target, op.source, op.sibling, op);
    drake.emit('drop:pending', item, target, op.source, op.sibling, op);
    ensurePendingObserver();
    requestApproval(op);
    return op;
  }

  function requestApproval (op) {
    var result;
    try {
      result = o.approve(op.el, op.target, op.source, op.sibling, op);
    } catch (err) {
      result = global.Promise.reject(err);
    }
    // Always normalize through a microtask so the `pending` event and the
    // placeholder are established before any terminal event can fire.
    global.Promise.resolve(result).then(onApprovalResolved, onApprovalRejected);

    function onApprovalResolved (decision) {
      if (isAcceptanceDecision(decision)) {
        settlePendingOp(op, 'approved', 'approved');
      } else {
        settlePendingOp(op, 'rejected', 'rejected');
      }
    }

    function onApprovalRejected (err) {
      op.error = err;
      settlePendingOp(op, 'rejected', 'promise-rejected');
    }
  }

  function isAcceptanceDecision (decision) {
    return decision !== false && decision !== 0 && decision !== '' &&
      decision !== null && decision !== void 0 && !!decision;
  }

  // outcome is one of: approved | rejected | canceled | lost | destroyed.
  function settlePendingOp (op, outcome, reason) {
    if (op.settled) {
      return false; // the same operation can only complete once
    }
    op.settled = true;
    op.reason = reason || outcome;
    var index = _pendingOps.indexOf(op);
    if (index !== -1) {
      _pendingOps.splice(index, 1);
    }
    if (outcome === 'approved' && isPendingAttached(op)) {
      commitPendingOp(op);
    } else if (outcome === 'approved') {
      // Approval arrived after the target (or the placeholder) was removed
      // by a page update; there is nothing valid to commit.
      discardPendingOp(op, 'lost', 'target-removed');
    } else {
      discardPendingOp(op, outcome, op.reason);
    }
    return true;
  }

  function isPendingAttached (op) {
    var el = op.placeholder;
    var target = op.target;
    if (!el || !target || !target.ownerDocument) {
      return false;
    }
    return target.ownerDocument.contains(target) && target.contains(el);
  }

  function commitPendingOp (op) {
    var el = op.placeholder;
    var target = op.target;
    classes.rm(el, o.pendingClass);
    // Commit at the placeholder's current position. We must NOT re-insert
    // using `op.sibling`: it was the reference node at drop time and can
    // be stale after later operations or page updates, which would move
    // this item across elements that landed afterwards.
    var liveSibling = nextEl(el);
    op.state = 'approved';
    op.finalSibling = liveSibling;
    drake.emit('drop', el, target, op.source, liveSibling);
    drake.emit('approved', el, target, op.source, liveSibling, op);
    drake.emit('dropApproved', el, target, op.source, liveSibling, op);
    drake.emit('pendingApproved', el, target, op.source, liveSibling, op);
    drake.emit('pendingEnd', el, target, op.source, op, op.state, op.reason);
  }

  function discardPendingOp (op, state, reason) {
    var el = op.placeholder;
    if (el && el.parentNode) {
      el.parentNode.removeChild(el); // only this operation's placeholder
    }
    if (el) {
      classes.rm(el, o.pendingClass);
    }
    op.state = state;
    emitPendingTerminal(op, state, reason);
  }

  function emitPendingTerminal (op, state, reason) {
    var el = op.placeholder;
    var target = op.target;
    var source = op.source;
    if (state === 'rejected') {
      drake.emit('rejected', el, target, source, op, reason);
      drake.emit('dropRejected', el, target, source, op, reason);
      drake.emit('pendingRejected', el, target, source, op, reason);
    } else {
      // canceled (explicit), lost (target disappeared), destroyed
      drake.emit('pendingCancel', el, target, source, op, reason);
      drake.emit('canceled', el, target, source, op, reason);
      drake.emit('pendingCanceled', el, target, source, op, reason);
      drake.emit('dropCanceled', el, target, source, op, reason);
    }
    drake.emit('pendingEnd', el, target, source, op, state, reason);
  }

  function ensurePendingObserver () {
    if (_pendingObserver) {
      return;
    }
    var Observer = global.MutationObserver || global.WebKitMutationObserver;
    if (!Observer) {
      return;
    }
    _pendingObserver = new Observer(sweepPendingTargets);
    _pendingObserver.observe(doc.body, { childList: true, subtree: true });
  }

  function stopPendingObserver () {
    if (_pendingObserver) {
      _pendingObserver.disconnect();
      _pendingObserver = null;
    }
  }

  function sweepPendingTargets () {
    var ops = _pendingOps.slice();
    for (var i = 0; i < ops.length; i++) {
      var op = ops[i];
      if (!op.settled && !isPendingAttached(op)) {
        settlePendingOp(op, 'lost', 'target-removed');
      }
    }
  }

  function isInitialPlacement (target, s) {
    var sibling;
    if (s !== void 0) {
      sibling = s;
    } else if (_mirror) {
      sibling = _currentSibling;
    } else {
      sibling = nextEl(_copy || _item);
    }
    return target === _source && sibling === _initialSibling;
  }

  function findDropTarget (elementBehindCursor, clientX, clientY) {
    var target = elementBehindCursor;
    while (target && !accepted()) {
      target = getParent(target);
    }
    return target;

    function accepted () {
      var droppable = isContainer(target);
      if (droppable === false) {
        return false;
      }

      var immediate = getImmediateChild(target, elementBehindCursor);
      var reference = getReference(target, immediate, clientX, clientY);
      var initial = isInitialPlacement(target, reference);
      if (initial) {
        return true; // should always be able to drop it right back where it was
      }
      return o.accepts(_item, target, _source, reference);
    }
  }

  function drag (e) {
    if (!_mirror) {
      return;
    }
    e.preventDefault();

    var clientX = getCoord('clientX', e) || 0;
    var clientY = getCoord('clientY', e) || 0;
    var x = clientX - _offsetX;
    var y = clientY - _offsetY;

    _mirror.style.left = x + 'px';
    _mirror.style.top = y + 'px';

    var item = _copy || _item;
    var elementBehindCursor = getElementBehindPoint(_mirror, clientX, clientY);
    var dropTarget = findDropTarget(elementBehindCursor, clientX, clientY);
    var changed = dropTarget !== null && dropTarget !== _lastDropTarget;
    if (changed || dropTarget === null) {
      out();
      _lastDropTarget = dropTarget;
      over();
    }
    var parent = getParent(item);
    if (dropTarget === _source && _copy && !o.copySortSource) {
      if (parent) {
        parent.removeChild(item);
      }
      return;
    }
    var reference;
    var immediate = getImmediateChild(dropTarget, elementBehindCursor);
    if (immediate !== null) {
      reference = getReference(dropTarget, immediate, clientX, clientY);
    } else if (o.revertOnSpill === true && !_copy) {
      reference = _initialSibling;
      dropTarget = _source;
    } else {
      if (_copy && parent) {
        parent.removeChild(item);
      }
      return;
    }
    if (
      (reference === null && changed) ||
      reference !== item &&
      reference !== nextEl(item)
    ) {
      _currentSibling = reference;
      dropTarget.insertBefore(item, reference);
      drake.emit('shadow', item, dropTarget, _source);
    }
    function moved (type) { drake.emit(type, item, _lastDropTarget, _source); }
    function over () { if (changed) { moved('over'); } }
    function out () { if (_lastDropTarget) { moved('out'); } }
  }

  function spillOver (el) {
    classes.rm(el, 'gu-hide');
  }

  function spillOut (el) {
    if (drake.dragging) { classes.add(el, 'gu-hide'); }
  }

  function renderMirrorImage () {
    if (_mirror) {
      return;
    }
    var rect = _item.getBoundingClientRect();
    _mirror = _item.cloneNode(true);
    _mirror.style.width = getRectWidth(rect) + 'px';
    _mirror.style.height = getRectHeight(rect) + 'px';
    classes.rm(_mirror, 'gu-transit');
    classes.add(_mirror, 'gu-mirror');
    o.mirrorContainer.appendChild(_mirror);
    touchy(documentElement, 'add', 'mousemove', drag);
    classes.add(o.mirrorContainer, 'gu-unselectable');
    drake.emit('cloned', _mirror, _item, 'mirror');
  }

  function removeMirrorImage () {
    if (_mirror) {
      classes.rm(o.mirrorContainer, 'gu-unselectable');
      touchy(documentElement, 'remove', 'mousemove', drag);
      getParent(_mirror).removeChild(_mirror);
      _mirror = null;
    }
  }

  function getImmediateChild (dropTarget, target) {
    var immediate = target;
    while (immediate !== dropTarget && getParent(immediate) !== dropTarget) {
      immediate = getParent(immediate);
    }
    if (immediate === documentElement) {
      return null;
    }
    return immediate;
  }

  function getReference (dropTarget, target, x, y) {
    var horizontal = o.direction === 'horizontal';
    var reference = target !== dropTarget ? inside() : outside();
    return reference;

    function outside () { // slower, but able to figure out any position
      var len = dropTarget.children.length;
      var i;
      var el;
      var rect;
      for (i = 0; i < len; i++) {
        el = dropTarget.children[i];
        rect = el.getBoundingClientRect();
        if (horizontal && (rect.left + rect.width / 2) > x) { return el; }
        if (!horizontal && (rect.top + rect.height / 2) > y) { return el; }
      }
      return null;
    }

    function inside () { // faster, but only available if dropped inside a child element
      var rect = target.getBoundingClientRect();
      if (horizontal) {
        return resolve(x > rect.left + getRectWidth(rect) / 2);
      }
      return resolve(y > rect.top + getRectHeight(rect) / 2);
    }

    function resolve (after) {
      return after ? nextEl(target) : target;
    }
  }

  function isCopy (item, container) {
    return typeof o.copy === 'boolean' ? o.copy : o.copy(item, container);
  }
}

function touchy (el, op, type, fn) {
  var touch = {
    mouseup: 'touchend',
    mousedown: 'touchstart',
    mousemove: 'touchmove'
  };
  var pointers = {
    mouseup: 'pointerup',
    mousedown: 'pointerdown',
    mousemove: 'pointermove'
  };
  var microsoft = {
    mouseup: 'MSPointerUp',
    mousedown: 'MSPointerDown',
    mousemove: 'MSPointerMove'
  };
  if (global.navigator.pointerEnabled) {
    crossvent[op](el, pointers[type], fn);
  } else if (global.navigator.msPointerEnabled) {
    crossvent[op](el, microsoft[type], fn);
  } else {
    crossvent[op](el, touch[type], fn);
    crossvent[op](el, type, fn);
  }
}

function whichMouseButton (e) {
  if (e.touches !== void 0) { return e.touches.length; }
  if (e.which !== void 0 && e.which !== 0) { return e.which; } // see https://github.com/bevacqua/dragula/issues/261
  if (e.buttons !== void 0) { return e.buttons; }
  var button = e.button;
  if (button !== void 0) { // see https://github.com/jquery/jquery/blob/99e8ff1baa7ae341e94bb89c3e84570c7c3ad9ea/src/event.js#L573-L575
    return button & 1 ? 1 : button & 2 ? 3 : (button & 4 ? 2 : 0);
  }
}

function getOffset (el) {
  var rect = el.getBoundingClientRect();
  return {
    left: rect.left + getScroll('scrollLeft', 'pageXOffset'),
    top: rect.top + getScroll('scrollTop', 'pageYOffset')
  };
}

function getScroll (scrollProp, offsetProp) {
  if (typeof global[offsetProp] !== 'undefined') {
    return global[offsetProp];
  }
  if (documentElement.clientHeight) {
    return documentElement[scrollProp];
  }
  return doc.body[scrollProp];
}

function getElementBehindPoint (point, x, y) {
  point = point || {};
  var state = point.className || '';
  var el;
  point.className += ' gu-hide';
  el = doc.elementFromPoint(x, y);
  point.className = state;
  return el;
}

function never () { return false; }
function always () { return true; }
function getRectWidth (rect) { return rect.width || (rect.right - rect.left); }
function getRectHeight (rect) { return rect.height || (rect.bottom - rect.top); }
function getParent (el) { return el.parentNode === doc ? null : el.parentNode; }
function isInput (el) { return el.tagName === 'INPUT' || el.tagName === 'TEXTAREA' || el.tagName === 'SELECT' || isEditable(el); }
function isEditable (el) {
  if (!el) { return false; } // no parents were editable
  if (el.contentEditable === 'false') { return false; } // stop the lookup
  if (el.contentEditable === 'true') { return true; } // found a contentEditable element in the chain
  return isEditable(getParent(el)); // contentEditable is set to 'inherit'
}

function nextEl (el) {
  return el.nextElementSibling || manually();
  function manually () {
    var sibling = el;
    do {
      sibling = sibling.nextSibling;
    } while (sibling && sibling.nodeType !== 1);
    return sibling;
  }
}

function getEventHost (e) {
  // on touchend event, we have to use `e.changedTouches`
  // see http://stackoverflow.com/questions/7192563/touchend-event-properties
  // see https://github.com/bevacqua/dragula/issues/34
  if (e.targetTouches && e.targetTouches.length) {
    return e.targetTouches[0];
  }
  if (e.changedTouches && e.changedTouches.length) {
    return e.changedTouches[0];
  }
  return e;
}

function getCoord (coord, e) {
  var host = getEventHost(e);
  var missMap = {
    pageX: 'clientX', // IE8
    pageY: 'clientY' // IE8
  };
  if (coord in missMap && !(coord in host) && missMap[coord] in host) {
    coord = missMap[coord];
  }
  return host[coord];
}

module.exports = dragula;
