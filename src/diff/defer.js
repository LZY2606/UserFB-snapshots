import options from '../options';

/**
 * Boundary-scoped deferred hydration.
 *
 * Enabled per hydration call with `hydrate(vnode, parent, { deferHydration: true })`.
 * A host vnode carrying `deferHydration` (or `hydrateOnInteraction`) marks a
 * subtree boundary. While it waits, its server-rendered wrapper is claimed but
 * left untouched: no components are created, no hooks run and no event
 * handlers are attached inside it.
 *
 * Discrete events that target a waiting boundary are queued on the boundary
 * that owns them, together with the original target, the control value at the
 * time and the order they happened in. The first trigger event (by default
 * `click` or `input`) hydrates the boundary and replays the earlier events.
 *
 * Replays never redispatch an event on the document: outside listeners have
 * already seen the original and would run twice. Instead the replay walks the
 * DOM path inside the freshly hydrated boundary, invoking that boundary's own
 * handlers in capture/bubble order with normal propagation semantics.
 */

const CAPTURE_REGEX = /(PointerCapture)$|Capture$/i;

/** Discrete event types queued while a boundary waits for hydration. */
const CAPTURE_EVENTS = [
	'click',
	'dblclick',
	'mousedown',
	'mouseup',
	'pointerdown',
	'pointerup',
	'touchstart',
	'touchend',
	'keydown',
	'keyup',
	'keypress',
	'input',
	'beforeinput',
	'change',
	'submit'
];

/** Event types that activate a waiting boundary by default. */
const DEFAULT_TRIGGERS = ['click', 'input'];

/** DOM element -> pending boundary record. */
const pendingByElement = new WeakMap();
/** DOM element of a boundary that finished hydrating -> its record. */
const resolvedByElement = new WeakMap();
/** Boundary vnode -> its record, so unmount can retire it. */
const recordByVNode = new WeakMap();
/** Documents that already have the capture listeners. */
const capturedDocuments = new WeakSet();

/** Stack of collectors for boundary markers found during a diff. */
const collectors = [];
/** Depth of hydration passes that defer nested boundaries. */
let deferDepth = 0;
/** Index used to keep captured events in their original order. */
let eventIndex = 0;
/** The function that hydrates one boundary subtree; installed by render.js. */
let boundaryHydrator = null;

/**
 * The event currently being dispatched by the browser that triggered an
 * activation. Handlers attached during that activation will see it through the
 * normal dispatch, so the queue must not replay it. Shared by every boundary
 * activated within the same dispatch (nested ones included).
 * @type {Event | null}
 */
let inFlightTrigger = null;

/** Vnode currently being re-hydrated by the boundary hydrator, if any. */
let activatingVNode = null;

/* -------------------------------------------------------------------------
 * Collection
 * ---------------------------------------------------------------------- */

/**
 * @typedef {object} DeferredHydrationOptions
 * @property {boolean} [deferHydration]
 * @property {boolean} [hydrateOnInteraction]
 * @property {string | string[]} [events] Events that activate a boundary
 */

/**
 * @typedef {object} BoundaryEntry
 * @property {any} vnode
 * @property {any} element
 * @property {any} globalContext
 * @property {string} namespace
 */

/**
 * @typedef {object} DeferredEvent
 * @property {number} index
 * @property {string} type
 * @property {any} target
 * @property {Event} original
 * @property {any} value
 * @property {any} checked
 */

/**
 * @typedef {object} BoundaryRecord
 * @property {any} vnode
 * @property {any} element
 * @property {DeferredHydrationOptions} config
 * @property {string[]} events
 * @property {DeferredEvent[]} queue
 * @property {BoundaryRecord[]} nested
 * @property {any} globalContext
 * @property {string} namespace
 * @property {boolean} active
 * @property {boolean} hydrated
 * @property {boolean} disposed
 */

/**
 * Enable deferred hydration for a pass and start collecting markers.
 * @param {DeferredHydrationOptions} config
 */
export function beginDeferredHydration(config) {
	/** @type {any} */
	const collector = [];
	collector.config = config;
	collectors.push(collector);
	deferDepth++;
}

/**
 * End a deferred hydration pass. Entries found during an activation are that
 * boundary's descendants and are registered as its nested boundaries.
 * @param {BoundaryRecord} [outer]
 */
export function finishDeferredHydration(outer) {
	const collector = collectors.pop();
	if (deferDepth) deferDepth--;
	registerEntries(collector, outer || null);
}

/** @returns {boolean} */
export function isDeferring() {
	return deferDepth > 0;
}

/**
 * @param {any} element
 * @returns {boolean}
 */
export function isPendingElement(element) {
	return pendingByElement.has(element);
}

/**
 * Note a host vnode that carries a boundary marker during a deferred diff.
 * @param {any} vnode
 * @param {any} element
 * @param {any} globalContext
 * @param {string} namespace
 */
export function noteBoundary(vnode, element, globalContext, namespace) {
	const collector = collectors[collectors.length - 1];
	if (collector && vnode !== activatingVNode) {
		collector.push({ vnode, element, globalContext, namespace });
	}
}

/**
 * The boundary vnode the hydrator is currently diffing. Its own marker should
 * not turn it into a nested boundary of itself.
 * @param {any} vnode
 */
export function setActivatingVNode(vnode) {
	activatingVNode = vnode;
}

/**
 * Whether this vnode is the boundary currently being re-hydrated, whose own
 * children must be diffed rather than deferred again.
 * @param {any} vnode
 * @returns {boolean}
 */
export function isActivatingVNode(vnode) {
	return !!vnode && vnode === activatingVNode;
}

/**
 * @param {any} vnode
 * @returns {boolean}
 */
export function isBoundaryVNode(vnode) {
	if (typeof vnode.type != 'string' || !vnode.props) return false;
	const props = vnode.props;
	return !!(
		props.deferHydration ||
		props['defer-hydration'] ||
		props['data-defer-hydration'] ||
		props.hydrateOnInteraction ||
		props['data-hydrate-on-interaction']
	);
}

/* -------------------------------------------------------------------------
 * Registration
 * ---------------------------------------------------------------------- */

/**
 * Turn collected markers into pending records.
 * @param {BoundaryEntry[]} entries
 * @param {BoundaryRecord | null} outer
 */
function registerEntries(entries, outer) {
	if (!entries || !entries.length) return;
	const config = entries.config || (outer && outer.config);
	if (!config) return;

	for (let i = 0; i < entries.length; i++) {
		const entry = entries[i];
		const element = entry.element;
		if (
			!element ||
			!element.parentNode ||
			pendingByElement.has(element) ||
			resolvedByElement.has(element)
		) {
			continue;
		}

		/** @type {BoundaryRecord} */
		const record = {
			vnode: entry.vnode,
			element,
			config,
			events: triggerEvents(config),
			queue: [],
			nested: [],
			globalContext: entry.globalContext,
			namespace: entry.namespace,
			active: false,
			hydrated: false,
			disposed: false
		};

		recordByVNode.set(entry.vnode, record);
		pendingByElement.set(element, record);
		if (outer) outer.nested.push(record);

		installCaptureListeners(element.ownerDocument);
	}
}

/**
 * @param {DeferredHydrationOptions} config
 * @returns {string[]}
 */
function triggerEvents(config) {
	let events = config.events;
	if (typeof events == 'string') events = events.split(/\s+/);
	if (!events || !events.length) return DEFAULT_TRIGGERS;
	return events.slice();
}

/* -------------------------------------------------------------------------
 * Capture
 * ---------------------------------------------------------------------- */

/**
 * Install one capture-phase listener per discrete event type on the document.
 * Capture phase guarantees the record is written before any outside handler
 * can stop the event from reaching the boundary.
 * @param {Document} doc
 */
function installCaptureListeners(doc) {
	if (!doc || capturedDocuments.has(doc)) return;
	capturedDocuments.add(doc);

	for (let i = 0; i < CAPTURE_EVENTS.length; i++) {
		doc.addEventListener(CAPTURE_EVENTS[i], onDocumentCapture, true);
	}
}

/**
 * @param {Event} event
 */
function onDocumentCapture(event) {
	const target = event.target;
	if (!target) return;

	const record = findPendingRecord(target);
	if (!record || record.disposed) return;

	queueEvent(record, event);

	// The browser keeps dispatching this event after this listener returns, so
	// handlers attached by the activation below see the trigger exactly once.
	// Only events captured *before* it are replayed.
	if (
		record.events.indexOf(event.type) != -1 &&
		!(event.type == 'input' && (event.isComposing || event.inputType == 'insertCompositionText'))
	) {
		const outer = inFlightTrigger;
		inFlightTrigger = event;
		try {
			activateBoundary(record);
		} finally {
			inFlightTrigger = outer;
		}
	}
}

/**
 * Walk up from the target to the closest waiting boundary.
 * @param {any} target
 * @returns {BoundaryRecord | null}
 */
function findPendingRecord(target) {
	let node = target;
	while (node) {
		const record = pendingByElement.get(node);
		if (record) return record;
		node = node.parentNode;
	}
	return null;
}

/**
 * @param {BoundaryRecord} record
 * @param {Event} event
 */
function queueEvent(record, event) {
	if (record.active || record.disposed) return;

	const target = event.target;
	let value, checked;
	if (target) {
		if (typeof target.value == 'string' && target.type != 'file') {
			value = target.value;
		}
		if (target.type == 'checkbox' || target.type == 'radio') {
			checked = target.checked;
		}
	}

	record.queue.push({
		index: eventIndex++,
		type: event.type,
		target,
		original: event,
		value,
		checked
	});
}

/* -------------------------------------------------------------------------
 * Activation
 * ---------------------------------------------------------------------- */

/**
 * Hydrate a waiting boundary and replay the events it captured.
 * @param {BoundaryRecord} record
 */
export function activateBoundary(record) {
	if (record.disposed || record.active) return;
	if (!record.element || !record.element.parentNode) {
		disposeRecord(record);
		return;
	}

	record.active = true;
	beginDeferredHydration(record.config);
	let ok = false;
	try {
		ok = boundaryHydrator ? boundaryHydrator(record) : false;
	} catch (e) {
		if (options._catchError) options._catchError(e, record.vnode);
	} finally {
		finishDeferredHydration(record);
	}
	record.active = false;

	if (record.disposed) return;
	if (!ok || !record.element || !record.element.parentNode) {
		disposeRecord(record);
		return;
	}

	record.hydrated = true;
	pendingByElement.delete(record.element);
	resolvedByElement.set(record.element, record);

	const queued = record.queue;
	record.queue = [];

	// Hydrate the nested scope a queued event actually addresses, from the
	// outside in, before that event is replayed. Other nested boundaries stay
	// pending: only the scope that is needed gets activated.
	for (let i = 0; i < queued.length; i++) {
		if (record.disposed) break;
		activateNestedFor(record, queued[i].target);
	}

	for (let i = 0; i < queued.length; i++) {
		if (record.disposed) break;
		const pending = queued[i];

		// The event that triggered this activation is still being dispatched by
		// the browser. Its handlers run normally, exactly once, so it is never
		// replayed.
		if (pending.original === inFlightTrigger) {
			restoreControlValue(pending);
			continue;
		}

		replayEvent(record, pending);
	}
}

/**
 * Activate every still-pending nested boundary that contains `target`.
 * @param {BoundaryRecord} outer
 * @param {any} target
 */
function activateNestedFor(outer, target) {
	if (!target || !outer.element || !target.isConnected) return;
	if (!isInside(target, outer.element)) return;

	for (let guard = 0; guard < 100; guard++) {
		const nested = findPendingRecord(target);
		if (!nested || nested == outer || nested.disposed) return;
		if (!isInside(target, nested.element)) return;
		activateBoundary(nested);
	}
}

/* -------------------------------------------------------------------------
 * Replay
 * ---------------------------------------------------------------------- */

/**
 * Deliver a captured event to the handlers inside the boundary, walking the
 * path the original event took without redispatching it on the document.
 * @param {BoundaryRecord} record
 * @param {DeferredEvent} pending
 */
function replayEvent(record, pending) {
	if (!record.element || record.disposed) return;
	const target = pending.target;
	if (!target || !target.isConnected || !isInside(target, record.element)) return;

	restoreControlValue(pending);

	// The original event object keeps the exact target identity and its family
	// (MouseEvent/InputEvent/...), including `data`, `inputType` and modifiers.
	// Its real dispatch has finished, so flags it carries are cleared first.
	const event = pending.original;
	if (!event || event.type != pending.type) return;

	try {
		event.cancelBubble = false;
	} catch (e) {}

	/** @type {any[]} */
	const path = [];
	let node = target;
	while (node) {
		path.push(node);
		if (node == record.element) break;
		node = node.parentNode;
	}
	if (path[path.length - 1] != record.element) return;

	let immediate = false;
	try {
		Object.defineProperty(event, 'stopImmediatePropagation', {
			configurable: true,
			value: function () {
				immediate = true;
				this.cancelBubble = true;
			}
		});
	} catch (e) {}

	let stopped = false;

	// Capture runs from the boundary root down to the target.
	for (let i = path.length - 1; i >= 0 && !stopped; i--) {
		stopped = invokeHandlers(path[i], event, pending.type, true, record);
		if (immediate) return;
	}

	// Then bubble from the target up to the boundary root. The path never
	// leaves the boundary, so outside listeners (which already ran) do not
	// run a second time.
	if (!stopped && event.bubbles !== false) {
		for (let i = 0; i < path.length && !stopped; i++) {
			stopped = invokeHandlers(path[i], event, pending.type, false, record);
			if (immediate) return;
		}
	}
}

/**
 * Invoke the capture or bubble handlers on one node.
 * @param {any} node
 * @param {Event} event
 * @param {string} type
 * @param {boolean} capture
 * @param {BoundaryRecord} record
 * @returns {boolean} Whether propagation should stop
 */
function invokeHandlers(node, event, type, capture, record) {
	const listeners = node._listeners;
	if (!listeners) return false;

	/** @type {string[]} */
	const names = [];
	for (let name in listeners) {
		if (typeof listeners[name] != 'function') continue;

		const isCapture = name.replace(CAPTURE_REGEX, '$1') != name;
		if (isCapture !== capture) continue;

		let eventName = name.slice(2);
		if (isCapture) eventName = eventName.replace(CAPTURE_REGEX, '$1');
		// `onClick` -> `click`, but camelCase custom events keep their casing.
		if (eventName[0] < 'a') eventName = eventName.toLowerCase();
		if (eventName == type) names.push(name);
	}

	for (let i = 0; i < names.length; i++) {
		try {
			Object.defineProperty(event, 'currentTarget', {
				configurable: true,
				value: node
			});
		} catch (e) {}

		try {
			const handler = listeners[names[i]];
			handler(options.event ? options.event(event) : event);
		} catch (e) {
			if (options._catchError) options._catchError(e, record.vnode);
			else throw e;
		}

		// A handler may have unmounted the boundary or replaced it with another
		// tree; nothing else in this queue may reach a component that later
		// occupies the same position.
		if (record.disposed || !record.element) return true;
		if (event.cancelBubble) return true;
	}

	return false;
}

/**
 * Put back the control value/checked state the user had when the event
 * happened. Hydration may have synchronized a controlled control.
 * @param {DeferredEvent} pending
 */
function restoreControlValue(pending) {
	const target = pending.target;
	if (!target || !target.isConnected) return;
	if (pending.value != null && typeof target.value == 'string') {
		if (target.value != pending.value) {
			try {
				target.value = pending.value;
			} catch (e) {}
		}
	}
	if (pending.checked != null && target.checked != pending.checked) {
		try {
			target.checked = pending.checked;
		} catch (e) {}
	}
}

/* -------------------------------------------------------------------------
 * Cleanup
 * ---------------------------------------------------------------------- */

/**
 * Retire a pending boundary and drop everything queued on it. Nested
 * boundaries are retired too, so no events queued for them can reach a
 * component that later occupies their position.
 * @param {BoundaryRecord} record
 * @param {boolean} [removeDom] Drop the untouched server DOM the boundary owns
 */
export function disposeRecord(record, removeDom) {
	if (record.disposed) return;
	record.disposed = true;
	record.queue = [];

	const nested = record.nested;
	for (let i = 0; i < nested.length; i++) {
		disposeRecord(nested[i], removeDom);
	}

	if (record.element) {
		pendingByElement.delete(record.element);
		resolvedByElement.delete(record.element);
		if (removeDom && record.element.parentNode) {
			// The boundary never hydrated, so every child is still server DOM.
			// A render that reuses this wrapper starts from an empty element.
			while (record.element.firstChild) {
				record.element.removeChild(record.element.firstChild);
			}
		}
	}
	recordByVNode.delete(record.vnode);
	record.element = null;
}

/**
 * Called from unmount for every vnode. A boundary replaced by another render,
 * or removed before its first interaction, must not keep its queued events:
 * they may never land on whatever later occupies the same position.
 * @param {any} vnode
 */
export function cleanDeferredVNode(vnode) {
	const record = recordByVNode.get(vnode);
	if (record) disposeRecord(record);
}

/**
 * A non-deferred render (or a replacement during one) touching a waiting
 * boundary supersedes it; drop its record and queue.
 * @param {any} element
 */
export function disposePendingElement(element) {
	const record = pendingByElement.get(element);
	if (record) disposeRecord(record, true);
}

/**
 * The boundary vnode changed identity during its hydration diff; keep the
 * unmount-time mapping pointing at the live vnode.
 * @param {BoundaryRecord} record
 * @param {any} vnode
 */
export function rekeyRecord(record, vnode) {
	recordByVNode.delete(record.vnode);
	record.vnode = vnode;
	recordByVNode.set(vnode, record);
}

/**
 * Install the function that hydrates one boundary subtree (render.js).
 * @param {(record: BoundaryRecord) => boolean} fn
 */
export function setBoundaryHydrator(fn) {
	boundaryHydrator = fn;
}

/**
 * @param {any} node
 * @param {any} ancestor
 * @returns {boolean}
 */
function isInside(node, ancestor) {
	let cursor = node;
	while (cursor) {
		if (cursor == ancestor) return true;
		cursor = cursor.parentNode;
	}
	return false;
}
