// Serialized markers for the opt-in `boundaryHandoff` stream option. They carry
// no extra elements: every Suspense boundary, including one that resolves
// synchronously, is delimited by comment nodes whose data holds the boundary's
// stable render id and its current server state. The client bridge
// (src/handoff.js) reconstructs boundary state and ancestry from these markers
// alone, so it can be attached after some chunks have already landed and still
// recover the current picture.
//
// Start marker grammar (id is the boundary's stable render id):
//   <!--$h?:id-->  pending: the fallback is shown, the server is still working
//   <!--$h:id-->   server: the resolved server content fills the range
//   <!--$h!:id-->  client: the server gave up, the client must rebuild it
//   <!--$h~:id-->  owned: the client bridge took the range over
// End markers are always <!--/$h:id-->.

import { encodeEntities } from './util.js';

export const HANDOFF_PREFIX = '$h';
export const PENDING_MARK = '?';
export const CLIENT_MARK = '!';
export const OWNED_MARK = '~';

/**
 * @param {string|number} id
 * @param {object} [state]
 * @param {boolean} [state.client] the server already gave up on this boundary
 * @param {boolean} [state.pending] the boundary is still waiting on the server
 * @returns {string}
 */
export function createHandoffStart(id, { client = false, pending = false } = {}) {
	const mark = client ? CLIENT_MARK : pending ? PENDING_MARK : '';
	return `<!--${HANDOFF_PREFIX}${mark}:${id}-->`;
}

/**
 * @param {string|number} id
 * @returns {string}
 */
export function createHandoffEnd(id) {
	return `<!--/${HANDOFF_PREFIX}:${id}-->`;
}

/**
 * Wrap an already serialized render result with a boundary's handoff markers.
 * Mirrors wrapWithSuspenseMarkers() in index.js for string, Array and Promise
 * results.
 * @param {string | Array | Promise} result
 * @param {string|number} id
 * @param {boolean} clientOnly
 * @returns {string | Array | Promise}
 */
export function wrapWithHandoffMarkers(result, id, clientOnly = false) {
	const start = createHandoffStart(id, { client: clientOnly });
	const end = createHandoffEnd(id);
	if (Array.isArray(result)) {
		result.unshift(start);
		result.push(end);
		return result;
	}
	if (result && typeof result.then === 'function') {
		return result.then(value =>
			wrapWithHandoffMarkers(value, id, clientOnly)
		);
	}
	return start + result + end;
}

/**
 * Replacement subtree for a boundary whose fallback was already streamed. The
 * island stays inert (no custom element registration) so the existing frame
 * gated preact-island path is untouched when handoff is off.
 * @param {string|number} id
 * @param {string} content
 * @returns {string}
 */
export function createHandoffSubtree(id, content) {
	return `<preact-handoff hidden data-target="${id}">${content}</preact-handoff>`;
}

/**
 * Mark an already flushed, still-pending boundary as abandoned by the server.
 * Runs as an inline script exactly like createClientRenderInstruction() so it
 * is applied in chunk order, but rewrites the handoff start marker instead.
 * @param {string|number} id
 * @param {string|undefined} nonce
 * @returns {string}
 */
export function createHandoffClientInstruction(id, nonce) {
	const target = `${HANDOFF_PREFIX}${PENDING_MARK}:${String(id)}`;
	const replacement = `${HANDOFF_PREFIX}${CLIENT_MARK}:${String(id)}`;
	return `<script${
		nonce ? ` nonce="${encodeEntities(nonce)}"` : ''
	}>(function(i,n){var c=document.createNodeIterator(document,128),x;while(c.nextNode()){x=c.referenceNode;if(x.nodeType===8&&x.data===i){x.data=n;break}}})(${JSON.stringify(
		target
	).replace(/</g, '\\u003c')},${JSON.stringify(replacement).replace(
		/</g,
		'\\u003c'
	)})</script>`;
}
