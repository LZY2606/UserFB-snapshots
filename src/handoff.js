// Client-side bridge for streams rendered with the `boundaryHandoff` option.
//
// All boundary state is derived from the comment markers the renderer emitted
// and is written back into them when the bridge changes a state:
//   <!--$h?:id-->  pending: the fallback is shown, the server is still working
//   <!--$h:id-->   server: the resolved server content fills the range
//   <!--$h!:id-->  client: the server gave up, the client must rebuild it
//   <!--$h~:id-->  owned: the bridge took the range over
//   <!--/$h:id-->  end of the range
// Inert preact-handoff islands carry deferred content until a frame moves it
// into the range. No state lives in a module-level registry and
// MutationObserver is not relied upon: every public call re-reads the DOM
// first, so the bridge can be attached after partial backfills already landed
// and never commits against nodes that went away.

const SHOW_COMMENT = 128;
const PREFIX = '$h';
const END_NAME = '/$h';
const PENDING_MARK = '?';
const CLIENT_MARK = '!';
const OWNED_MARK = '~';
const HANDOFF_ISLAND = 'preact-handoff';

/**
 * @typedef {'pending'|'server'|'client'|'owned'|'removed'} BoundaryState
 *
 * @typedef {object} BoundaryRecord
 * @property {string} id
 * @property {BoundaryState} state
 * @property {Comment} start real start comment node of the range
 * @property {Comment} end real end comment node of the range
 * @property {string | null} parentId nearest enclosing boundary id at scan time
 * @property {boolean} preparing a prepare() call is currently in flight
 * @property {AbortController | null} controller
 * @property {boolean} prepSettled revocation/disconnect won the race
 * @property {Function | null} dispose dispose of a committed handoff
 * @property {{ promise: Promise<boolean>, resolve: (value: boolean) => void } | null} activation
 */

/**
 * Parse a start marker.
 * @param {string} data comment text
 * @returns {{ id: string, state: BoundaryState } | null}
 */
function parseStartMarker(data) {
	if (data[0] !== '$' || data[1] !== 'h') return null;
	let index = 2;
	/** @type {BoundaryState} */
	let state = 'server';
	const mark = data[index];
	if (mark === PENDING_MARK) {
		state = 'pending';
		index++;
	} else if (mark === CLIENT_MARK) {
		state = 'client';
		index++;
	} else if (mark === OWNED_MARK) {
		state = 'owned';
		index++;
	}
	if (data[index] !== ':') return null;
	return { id: data.slice(index + 1), state };
}

/**
 * @param {string} data
 * @returns {string | null}
 */
function parseEndMarker(data) {
	return data.startsWith(END_NAME + ':')
		? data.slice(END_NAME.length + 1)
		: null;
}

/**
 * Serialize a start marker, mirroring the renderer's marker grammar so the
 * current state stays encoded in the DOM itself.
 * @param {string} id
 * @param {BoundaryState} state
 * @returns {string}
 */
function formatStartMarker(id, state) {
	const mark =
		state === 'pending'
			? PENDING_MARK
			: state === 'client'
				? CLIENT_MARK
				: state === 'owned'
					? OWNED_MARK
					: '';
	return `${PREFIX}${mark}:${id}`;
}

/**
 * Track Suspense scopes streamed with `boundaryHandoff: true` and hand their
 * real DOM ranges over to caller-supplied hydration/rebuild code.
 *
 * @param {Element} root element that receives the streamed HTML (one render)
 * @param {object} [options]
 * @param {(details: { id: string, mode: 'server'|'client', start: Comment, end: Comment, signal: AbortSignal }) => ({ commit: () => void, dispose: () => void }|Promise<{ commit: () => void, dispose: () => void }>)} options.prepare
 * @param {(error: unknown, id: string) => void} [options.onError]
 */
export function createBoundaryHandoff(root, options = {}) {
	const { prepare, onError } = options;
	if (typeof prepare !== 'function') {
		throw new TypeError('createBoundaryHandoff: options.prepare is required');
	}
	const document = root.ownerDocument || globalThis.document;

	/** @type {Map<string, BoundaryRecord>} */
	const records = new Map();
	/** Ids that were once known and are dead forever: same-id nodes never revive. */
	const tombstones = new Set();
	/** @type {string[]} scan order of the currently live boundaries */
	let liveOrder = [];
	let disconnected = false;
	/** Ids whose backfill frame is already queued. */
	const scheduledFrames = new Set();

	function reportError(error, id) {
		if (typeof onError === 'function') {
			try {
				onError(error, id);
			} catch {
				// Error reporting must never break boundary bookkeeping.
			}
		}
	}

	function safeRun(fn, id) {
		try {
			fn();
			return true;
		} catch (error) {
			reportError(error, id);
			return false;
		}
	}

	/**
	 * Walk every handoff comment under root in DOM order, pairing starts with
	 * their end markers while tracking nesting.
	 * @returns {Array<{ id: string, state: BoundaryState, start: Comment, end: Comment, parentId: string | null }>}
	 */
	function scanMarkers() {
		const pairs = [];
		const stack = [];
		const walker = document.createTreeWalker(root, SHOW_COMMENT);
		let node;
		let ordinal = 0;
		while ((node = walker.nextNode())) {
			const endId = parseEndMarker(node.data);
			if (endId !== null) {
				if (tombstones.has(endId)) continue;
				for (let i = stack.length - 1; i >= 0; i--) {
					if (stack[i].id === endId) {
						const entry = stack.splice(i, 1)[0];
						if (
							node.isConnected &&
							entry.node.isConnected &&
							node.parentNode &&
							node.parentNode === entry.node.parentNode
						) {
							pairs.push({
								id: endId,
								state: entry.state,
								start: entry.node,
								end: node,
								parentId: entry.parentId,
								order: entry.order
							});
						}
						break;
					}
				}
			} else {
				const parsed = parseStartMarker(node.data);
				if (parsed && !tombstones.has(parsed.id)) {
					stack.push({
						id: parsed.id,
						state: parsed.state,
						node,
						order: ordinal++,
						parentId: stack.length ? stack[stack.length - 1].id : null
					});
				}
			}
		}
		// DOM order follows the start markers, not the point where each range
		// happens to close.
		pairs.sort((a, b) => a.order - b.order);
		return pairs;
	}

	/** @returns {Map<string, Element>} connected handoff islands by target id */
	function connectedIslands() {
		const islands = new Map();
		for (const island of root.querySelectorAll(HANDOFF_ISLAND)) {
			if (island.isConnected) {
				islands.set(String(island.getAttribute('data-target')), island);
			}
		}
		return islands;
	}

	/**
	 * Move an inert preact-handoff island's content into its boundary range on
	 * the next animation frame, mirroring the streamed preact-island behaviour.
	 * The boundary stays pending until the replacement actually lands, at which
	 * point the start marker itself flips to the server state.
	 * @param {Element} island
	 * @param {string} id
	 */
	function scheduleBackfill(island, id) {
		if (scheduledFrames.has(id)) return;
		scheduledFrames.add(id);
		const requestFrame =
			root.ownerDocument?.defaultView?.requestAnimationFrame ||
			globalThis.requestAnimationFrame;
		if (typeof requestFrame !== 'function') return;
		requestFrame(() => {
			scheduledFrames.delete(id);
			if (disconnected || tombstones.has(id)) {
				if (island.isConnected) island.remove();
				return;
			}
			// A newer chunk may have replaced the parked island.
			const activeIsland = island.isConnected
				? island
				: connectedIslands().get(id);
			if (!activeIsland) return;
			const pair = scanMarkers().find(
				entry => entry.id === id && entry.state === 'pending'
			);
			if (!pair || pair.start.parentNode !== pair.end.parentNode) {
				activeIsland.remove();
				return;
			}
			const { start, end } = pair;
			let node = start.nextSibling;
			while (node && node !== end) {
				const next = node.nextSibling;
				node.remove();
				node = next;
			}
			let child = activeIsland.firstChild;
			let cursor = start;
			while (child) {
				const next = child.nextSibling;
				cursor.after(child);
				cursor = child;
				child = next;
			}
			activeIsland.remove();
			// The replacement has really happened: only now mark it server.
			start.data = formatStartMarker(id, 'server');
		});
	}

	/** @param {BoundaryRecord} record */
	function isLive(record) {
		return record.state !== 'removed' && !tombstones.has(record.id);
	}

	/**
	 * @param {BoundaryRecord} record
	 * @param {string} ancestorId
	 */
	function isDescendant(record, ancestorId) {
		let parentId = record.parentId;
		const seen = new Set();
		while (parentId && !seen.has(parentId)) {
			if (parentId === ancestorId) return true;
			seen.add(parentId);
			const parent = records.get(parentId);
			parentId = parent ? parent.parentId : null;
		}
		return false;
	}

	/**
	 * Invalidate one record: abort its preparation, dispose any committed
	 * handoff, tombstone the id and settle a waiting activate() with false.
	 * A tombstoned id never comes back even if same-id nodes appear later.
	 * @param {BoundaryRecord} record
	 */
	function invalidate(record) {
		if (record.state === 'removed') return;
		const activation = record.activation;
		tombstones.add(record.id);
		record.state = 'removed';
		record.preparing = false;
		record.activation = null;
		// Revocation always aborts the signal, including a scope whose prepare
		// already committed: callers use it as the synchronous teardown notice.
		if (record.controller) {
			record.prepSettled = true;
			try {
				record.controller.abort(
					new DOMException('The boundary was revoked.', 'AbortError')
				);
			} catch {
				record.controller.abort();
			}
		}
		if (record.dispose) {
			safeRun(record.dispose, record.id);
			record.dispose = null;
		}
		if (activation) activation.resolve(false);
	}

	/** Revoke every boundary nested inside `owner` before it takes over. */
	function revokeDescendants(owner) {
		for (const record of records.values()) {
			if (isLive(record) && isDescendant(record, owner.id)) {
				invalidate(record);
			}
		}
	}

	/**
	 * Re-read the DOM and reconcile every known record. Runs synchronously at
	 * the start of snapshot()/activate() and again before a prepared commit, so
	 * nothing is ever committed against stale nodes.
	 */
	function syncFromDom() {
		if (disconnected) return;
		const pairs = scanMarkers();
		const islands = connectedIslands();
		const liveIds = new Set();
		const order = [];

		for (const pair of pairs) {
			if (tombstones.has(pair.id)) continue;
			liveIds.add(pair.id);
			order.push(pair.id);
			if (pair.state === 'pending' && islands.has(pair.id)) {
				scheduleBackfill(islands.get(pair.id), pair.id);
			}
			const existing = records.get(pair.id);
			if (existing) {
				existing.start = pair.start;
				existing.end = pair.end;
				existing.parentId = pair.parentId;
				// The marker comment is the source of truth for server-driven
				// states. An in-memory owned boundary keeps its ownership unless
				// the DOM itself carries the owned marker.
				if (existing.state !== 'owned' || pair.state === 'owned') {
					existing.state = pair.state;
				}
			} else {
				/** @type {BoundaryRecord} */
				const record = {
					id: pair.id,
					state: pair.state,
					start: pair.start,
					end: pair.end,
					parentId: pair.parentId,
					preparing: false,
					controller: null,
					prepSettled: false,
					dispose: null,
					activation: null
				};
				records.set(pair.id, record);
			}
		}

		// Islands whose markers never appeared are dead content.
		for (const island of root.querySelectorAll(HANDOFF_ISLAND)) {
			if (
				island.isConnected &&
				!liveIds.has(String(island.getAttribute('data-target')))
			) {
				island.remove();
			}
		}

		// Markers that disappeared from the DOM are dead. Their ids can never be
		// reused by later nodes.
		for (const record of records.values()) {
			if (isLive(record) && !liveIds.has(record.id)) {
				invalidate(record);
			}
		}

		// A boundary covered by an enclosing client/owned scope has no
		// independent server result anymore.
		for (const record of records.values()) {
			if (!isLive(record)) continue;
			let parentId = record.parentId;
			const seen = new Set();
			while (parentId && !seen.has(parentId)) {
				const parent = records.get(parentId);
				if (
					parent &&
					(parent.state === 'client' || parent.state === 'owned')
				) {
					invalidate(record);
					break;
				}
				seen.add(parentId);
				parentId = parent ? parent.parentId : null;
			}
		}

		liveOrder = order.filter(id => !tombstones.has(id));
	}

	/** Nearest enclosing boundary that is still live, else null. */
	function liveParentId(record) {
		let parentId = record.parentId;
		const seen = new Set();
		while (parentId && !seen.has(parentId)) {
			const parent = records.get(parentId);
			if (parent && isLive(parent)) return parent.id;
			seen.add(parentId);
			parentId = parent ? parent.parentId : null;
		}
		return null;
	}

	function snapshot() {
		syncFromDom();
		const entries = [];
		for (const id of liveOrder) {
			const record = records.get(id);
			if (record && isLive(record)) {
				entries.push({
					id: record.id,
					parentId: liveParentId(record),
					state: record.state,
					preparing: record.preparing
				});
			}
		}
		// Dead but still known records trail the live ones; their order is not
		// significant.
		for (const record of records.values()) {
			if (!isLive(record)) {
				entries.push({
					id: record.id,
					parentId: liveParentId(record),
					state: 'removed',
					preparing: false
				});
			}
		}
		return entries;
	}

	/**
	 * @param {string} id
	 * @returns {Promise<boolean>}
	 */
	function activate(id) {
		if (disconnected) return Promise.resolve(false);
		syncFromDom();
		const record = records.get(String(id));
		if (!record || !isLive(record)) return Promise.resolve(false);
		// Fallbacks are not finished content; only server/client scopes hand off.
		if (record.state === 'pending') return Promise.resolve(false);
		if (record.state === 'owned') return Promise.resolve(true);
		if (record.state !== 'server' && record.state !== 'client') {
			return Promise.resolve(false);
		}
		// Concurrent activate() calls share one preparation and its result.
		if (record.activation) return record.activation.promise;

		const mode = record.state;
		const controller = new AbortController();
		let resolveActivation;
		const promise = new Promise(resolve => {
			resolveActivation = resolve;
		});
		record.activation = { promise, resolve: resolveActivation };
		record.controller = controller;
		record.preparing = true;
		record.prepSettled = false;

		const finish = value => {
			record.preparing = false;
			record.activation = null;
			resolveActivation(value);
		};

		// prepare() starts synchronously (it may still load asynchronously) so
		// concurrent activate() calls observe the shared preparation at once and
		// callers can assert the call count in the same turn.
		let preparation;
		try {
			preparation = prepare({
				id: record.id,
				mode,
				start: record.start,
				end: record.end,
				signal: controller.signal
			});
		} catch (error) {
			record.prepSettled = true;
			try {
				controller.abort(
					new DOMException('Boundary preparation failed.', 'AbortError')
				);
			} catch {
				controller.abort();
			}
			reportError(error, record.id);
			finish(false);
			return promise;
		}

		Promise.resolve(preparation)
			.then(result => {
				const disposeResult = () => {
					if (result && typeof result.dispose === 'function') {
						safeRun(result.dispose, record.id);
					}
				};
				// Revocation, removal or disconnect while prepare() was running.
				// A late prepare result is disposed, never committed.
				if (record.prepSettled || disconnected) {
					disposeResult();
					if (!record.prepSettled) {
						record.prepSettled = true;
						finish(false);
					}
					return;
				}
				// Re-check the live DOM in the same turn before touching it: only
				// commit while the exact range prepare() saw is still valid and
				// the mode did not change underneath us.
				syncFromDom();
				if (
					!isLive(record) ||
					record.state !== mode ||
					controller.signal.aborted
				) {
					record.prepSettled = true;
					if (!controller.signal.aborted) {
						try {
							controller.abort(
								new DOMException(
									'The boundary changed before commit.',
									'AbortError'
								)
							);
						} catch {
							controller.abort();
						}
					}
					disposeResult();
					finish(false);
					return;
				}
				// Take ownership, revoke descendants, then commit - all in one
				// synchronous step so no listener can install against dead nodes.
				revokeDescendants(record);
				record.state = 'owned';
				record.start.data = formatStartMarker(record.id, 'owned');
				const dispose =
					result && typeof result.dispose === 'function'
						? result.dispose
						: () => {};
				record.dispose = dispose;
				const committed = safeRun(() => result.commit(), record.id);
				record.prepSettled = true;
				if (!committed) {
					// commit() is contractually non-throwing; if it throws anyway,
					// dispose the prepared resources and hand the range back.
					safeRun(dispose, record.id);
					record.state = mode;
					record.start.data = formatStartMarker(record.id, mode);
					record.dispose = null;
					finish(false);
				} else {
					finish(true);
				}
			})
			.catch(error => {
				if (record.prepSettled) return;
				record.prepSettled = true;
				if (!controller.signal.aborted) {
					try {
						controller.abort(
							new DOMException(
								'Boundary preparation failed.',
								'AbortError'
							)
						);
					} catch {
						controller.abort();
					}
				}
				reportError(error, record.id);
				// The range stays valid, so a later activate() can retry.
				finish(false);
			});

		return promise;
	}

	function disconnect() {
		if (disconnected) return;
		disconnected = true;
		for (const record of records.values()) {
			invalidate(record);
		}
	}

	// Recover state and ancestry from whatever is already in the DOM, and queue
	// backfill frames for islands that landed before the bridge was attached.
	syncFromDom();

	return { snapshot, activate, disconnect };
}

export default createBoundaryHandoff;
