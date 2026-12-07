import options from './options';
import { isArray } from './util';

/** Events recorded while a boundary waits for hydration. */
const DEFER_EVENTS = ['click', 'input'];

/**
 * Where the current hydration pass is. `targets` is null on the first pass,
 * where every marked boundary waits. While one boundary activates it holds the
 * nodes whose events caused the activation: boundaries that contain one of
 * them hydrate now, the rest keep waiting.
 * @type {{ targets: any[] | null } | null}
 */
let deferring = null;

/** @type {((record: DeferredBoundary) => void) | null} */
let hydrateBoundary = null;

/**
 * @typedef {object} DeferredBoundary
 * @property {any} vnode
 * @property {any} dom
 * @property {any} parentDom
 * @property {object} globalContext
 * @property {string} namespace
 * @property {any[]} queue
 * @property {DeferredBoundary[]} nested
 * @property {boolean} active
 * @property {boolean} hydrated
 * @property {boolean} dead
 * @property {boolean} scheduled
 * @property {(e: Event) => void} listener
 */

/** Known boundaries, keyed by the element they own. */
const boundaries = new WeakMap();

export function beginDeferral() {
	deferring = { targets: null };
}

export function endDeferral() {
	deferring = null;
}

/**
 * Run `fn` with the nodes that have to hydrate now.
 * @param {any[]} targets
 * @param {() => void} fn
 */
export function enterActivation(targets, fn) {
	const previous = deferring;
	deferring = { targets };
	try {
		fn();
	} finally {
		deferring = previous;
	}
}

export function setBoundaryHydrator(fn) {
	hydrateBoundary = fn;
}

/**
 * Whether a host element opts into interaction hydration. Both a prop and a
 * DOM attribute work, so server output can carry the marker without the client
 * having to render the subtree to find it.
 * @param {any} props
 */
export function hasBoundaryMarker(props) {
	return (
		props != null &&
		(props.hydrateOnInteraction || props['data-hydrate'] == 'interaction')
	);
}

/**
 * Whether a marked element waits for a later interaction.
 * @param {any} dom
 */
export function shouldDeferBoundary(dom) {
	if (deferring == null) return false;
	const targets = deferring.targets;
	if (targets == null) return true;
	for (let i = 0; i < targets.length; i++) {
		const target = targets[i];
		if (target && (target == dom || dom.contains(target))) return false;
	}
	return true;
}

/** @param {any} dom */
export function getBoundary(dom) {
	return boundaries.get(dom);
}

/**
 * Take ownership of a server-rendered element. Meeting the same element again
 * keeps the existing record, and with it the queue events have built up.
 * @param {any} vnode
 * @param {any} dom
 * @param {object} globalContext
 * @param {string} namespace
 * @param {any} parentDom
 */
export function registerBoundary(
	vnode,
	dom,
	globalContext,
	namespace,
	parentDom
) {
	let record = boundaries.get(dom);
	if (record != null && !record.dead) {
		record.vnode = vnode;
		record.globalContext = globalContext;
		record.namespace = namespace;
		record.parentDom = parentDom;
		vnode._defer = record;
		return record;
	}

	record = {
		vnode,
		dom,
		parentDom,
		globalContext,
		namespace,
		queue: [],
		nested: [],
		active: false,
		hydrated: false,
		dead: false,
		scheduled: false,
		listener: null
	};

	record.listener = e => deferEvent(record, e);
	for (let i = 0; i < DEFER_EVENTS.length; i++) {
		dom.addEventListener(DEFER_EVENTS[i], record.listener, true);
	}

	boundaries.set(dom, record);
	vnode._defer = record;
	return record;
}

/**
 * Drop a boundary with everything it was waiting to replay, so no queued event
 * can reach a component that later occupies the same position.
 * @param {DeferredBoundary} record
 */
export function destroyBoundary(record) {
	if (record == null || record.dead) return;
	record.dead = true;
	record.queue.length = 0;
	record.scheduled = false;
	for (let i = 0; i < DEFER_EVENTS.length; i++) {
		record.dom.removeEventListener(DEFER_EVENTS[i], record.listener, true);
	}
	for (let i = 0; i < record.nested.length; i++) {
		if (record.nested[i] != record) destroyBoundary(record.nested[i]);
	}
	record.nested.length = 0;
	if (boundaries.get(record.dom) == record) boundaries.delete(record.dom);
	if (record.vnode && record.vnode._defer == record) record.vnode._defer = null;
}

/**
 * Find boundaries nested in a skipped range so a click inside one can hydrate
 * just that range and leave the outer one waiting. Only host elements are
 * followed: a component's output isn't in the tree while it is deferred, so
 * boundaries under one are registered when its boundary hydrates.
 * @param {DeferredBoundary} record
 */
export function discoverNested(record) {
	scanChildren(
		record.vnode.props && record.vnode.props.children,
		record,
		record.dom
	);
}

/**
 * @param {any} children
 * @param {DeferredBoundary} record
 * @param {any} container
 */
function scanChildren(children, record, container) {
	let cursor = container.firstChild;
	/** @type {any[]} */
	const flat = [];
	flatten(children, flat);

	for (let i = 0; i < flat.length; i++) {
		const child = flat[i];
		if (child == null || typeof child == 'boolean') continue;
		if (typeof child == 'string' || typeof child == 'number') {
			while (cursor && cursor.nodeType != 3) cursor = cursor.nextSibling;
			if (cursor) cursor = cursor.nextSibling;
			continue;
		}
		// A component's output, and anything that isn't a Preact vnode, can't
		// be mapped to server DOM without rendering it.
		if (typeof child != 'object' || typeof child.type != 'string') return;

		let node = cursor;
		while (node && !(node.nodeType == 1 && node.localName == child.type)) {
			node = node.nextSibling;
		}
		if (!node) return;
		cursor = node.nextSibling;

		if (hasBoundaryMarker(child.props)) {
			child._parent = record.vnode;
			child._depth = (record.vnode._depth || 0) + 1;
			let nested = registerBoundary(
				child,
				node,
				record.globalContext,
				node.namespaceURI || record.namespace,
				container
			);
			if (record.nested.indexOf(nested) == -1) record.nested.push(nested);
		} else {
			scanChildren(child.props && child.props.children, record, node);
		}
	}
}

/**
 * @param {any} children
 * @param {any[]} out
 */
function flatten(children, out) {
	if (children == null || typeof children == 'boolean') return;
	if (isArray(children)) {
		for (let i = 0; i < children.length; i++) flatten(children[i], out);
	} else {
		out.push(children);
	}
}

/** @param {DeferredBoundary} record @param {Event} e */
function deferEvent(record, e) {
	if (record.dead || record.active || record.hydrated) return;
	const target = e.target;
	record.queue.push({
		type: e.type,
		event: e,
		target,
		// An input keeps taking characters while the boundary waits. Handlers
		// must see the value the event was dispatched with, in order.
		value: target && target.value,
		checked: target && target.checked,
		liveValue: undefined,
		liveChecked: undefined
	});
	if (!record.scheduled) {
		record.scheduled = true;
		queueMicrotask(() => flush(record));
	}
}

/**
 * Activate the boundary that owns the queued events and replay them. Events
 * whose target lives in a nested boundary belong there: that boundary listened
 * to the same dispatch, has its own queue and hydrates only its own range.
 * @param {DeferredBoundary} record
 */
function flush(record) {
	record.scheduled = false;
	if (record.dead || record.active || record.hydrated) return;
	if (record.dom.parentNode !== record.parentDom) {
		// Removed without going through Preact. A later tree at this position
		// must not inherit these events.
		destroyBoundary(record);
		return;
	}

	const queue = record.queue;
	/** @type {any[]} */
	const own = [];
	for (let i = 0; i < queue.length; i++) {
		if (innermost(record, queue[i].target) == null) own.push(queue[i]);
	}
	record.queue = [];
	if (own.length == 0) {
		// Only events that belong to nested boundaries: their own microtasks
		// drain them, so nothing here is lost and nothing replays twice.
		return;
	}

	record.active = true;
	for (let i = 0; i < DEFER_EVENTS.length; i++) {
		record.dom.removeEventListener(DEFER_EVENTS[i], record.listener, true);
	}

	if (hydrateBoundary == null) return;
	enterActivation(
		own.map(d => d.target),
		() => hydrateBoundary(record)
	);
	record.hydrated = true;
	record.active = false;

	// The interfaces can move the caret while the handlers run; keep what the
	// user sees now.
	for (let i = 0; i < own.length; i++) {
		const target = own[i].target;
		if (!target || !isInside(record, target)) continue;
		if (own[i].liveValue === undefined) {
			own[i].liveValue = target.value;
			own[i].liveChecked = target.checked;
		}
	}

	for (let i = 0; i < own.length && !record.dead; i++) {
		if (isInside(record, own[i].target)) replay(record, own[i]);
	}

	for (let i = 0; i < own.length; i++) {
		const deferred = own[i];
		const target = deferred.target;
		if (!target || !isInside(record, target)) continue;
		setField(target, 'value', deferred.liveValue);
		setField(target, 'checked', deferred.liveChecked);
	}
}

/**
 * The closest nested pending boundary that owns `target`.
 * @param {DeferredBoundary} record
 * @param {any} target
 */
function innermost(record, target) {
	for (let node = target; node && node != record.dom; node = node.parentNode) {
		const nested = boundaries.get(node);
		if (
			nested != null &&
			nested != record &&
			!nested.dead &&
			!nested.hydrated
		) {
			return nested;
		}
	}
	return null;
}

/**
 * @param {DeferredBoundary} record
 * @param {any} target
 */
function isInside(record, target) {
	return (
		target != null &&
		!record.dead &&
		(target == record.dom || record.dom.contains(target))
	);
}

/**
 * Run the handlers on the path from the boundary to the original target:
 * capture from the outside in, then bubble from the target out. The event is
 * not dispatched again, so listeners outside the boundary already ran exactly
 * once on the real dispatch.
 * @param {DeferredBoundary} record
 * @param {any} deferred
 */
function replay(record, deferred) {
	const target = deferred.target;
	const path = [];
	for (let node = target; node; node = node.parentNode) {
		path.push(node);
		if (node == record.dom) break;
	}

	// The handler must see the value of this event, not the latest one.
	setField(target, 'value', deferred.value);
	setField(target, 'checked', deferred.checked);

	const event = replayedEvent(deferred.event);
	for (let i = path.length - 1; i >= 0; i--) {
		invoke(record, path[i], deferred.type, true, event);
		if (event.cancelBubble) return;
	}
	for (let i = 0; i < path.length; i++) {
		invoke(record, path[i], deferred.type, false, event);
		if (event.cancelBubble) return;
	}
}

/**
 * The native event with a settable `currentTarget`. Everything else, including
 * the target's identity, is the browser's event.
 * @param {Event} native
 */
function replayedEvent(native) {
	/** @type {any} */
	let current = null;
	return new Proxy(native, {
		get(target, prop) {
			if (prop == 'currentTarget') return current;
			const value = Reflect.get(target, prop, target);
			return typeof value == 'function' ? value.bind(target) : value;
		},
		set(target, prop, value) {
			if (prop == 'currentTarget') {
				current = value;
				return true;
			}
			return Reflect.set(target, prop, value, target);
		}
	});
}

/**
 * Call one handler on a node. Preact keeps handlers under the `on*` prop name
 * plus `Capture`, which also covers custom casing like `oninput`.
 * @param {DeferredBoundary} record
 * @param {any} node
 * @param {string} type
 * @param {boolean} capture
 * @param {any} event
 */
function invoke(record, node, type, capture, event) {
	const listeners = node._listeners;
	if (listeners == null) return;
	const name = 'on' + type.charAt(0).toUpperCase() + type.slice(1);
	const handler = listeners[name + (capture ? 'Capture' : '')];
	if (typeof handler != 'function') return;

	event.currentTarget = node;
	try {
		handler(options.event ? options.event(event) : event);
	} catch (e) {
		options._catchError(e, record.vnode);
	}
}

/** @param {any} target @param {string} name @param {any} value */
function setField(target, name, value) {
	if (value === undefined) return;
	try {
		target[name] = value;
	} catch (e) {}
}
