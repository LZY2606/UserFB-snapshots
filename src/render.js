import { EMPTY_OBJ, MODE_HYDRATE, NULL, VNODE_MARKER } from './constants';
import { commitRoot, diff } from './diff/index';
import {
	beginDeferredHydration,
	finishDeferredHydration,
	rekeyRecord,
	setActivatingVNode,
	setBoundaryHydrator
} from './diff/defer';
import { createVNode, Fragment } from './create-element';
import options from './options';
import { assign, slice } from './util';

/**
 * Hydrate one deferred boundary subtree in place.
 *
 * The boundary's vnode was claimed during the initial pass but its children
 * were never diffed. Re-diffing it in hydration mode against the DOM that is
 * still there creates its components, runs hooks and attaches handlers, while
 * nested boundaries found on the way stay pending until their own event.
 *
 * @param {import('./diff/defer').BoundaryRecord} record
 * @returns {boolean}
 */
setBoundaryHydrator(record => {
	const oldVNode = record.vnode;
	const element = record.element;
	if (!oldVNode || !oldVNode._parent || !element || !element.parentNode) {
		return false;
	}

	const parentVNode = oldVNode._parent;
	const index = oldVNode._index;
	const newVNode = assign({ constructor: VNODE_MARKER }, oldVNode);
	newVNode._original = oldVNode._original + 1;
	// Children were never created, force a fresh diff of the subtree.
	newVNode._children = NULL;
	if (options.vnode) options.vnode(newVNode);

	let commitQueue = [],
		refQueue = [];

	setActivatingVNode(newVNode);
	try {
		diff(
			element.parentNode,
			newVNode,
			oldVNode,
			record.globalContext,
			record.namespace,
			[element],
			commitQueue,
			element,
			true,
			refQueue
		);
	} finally {
		setActivatingVNode(NULL);
	}

	commitRoot(commitQueue, newVNode, refQueue);

	parentVNode._children[index] = newVNode;
	oldVNode._parent = oldVNode._dom = NULL;
	rekeyRecord(record, newVNode);

	return !!newVNode._dom;
});

/**
 * Render a Preact virtual node into a DOM element
 * @param {import('./internal').ComponentChild} vnode The virtual node to render
 * @param {import('./internal').PreactElement} parentDom The DOM element to render into
 * @param {import('./internal').RenderOptions} [options] Optional render behaviour
 */
export function render(vnode, parentDom, renderOptions) {
	if (options._root) options._root(vnode, parentDom);

	// https://github.com/preactjs/preact/issues/3794
	// https://github.com/preactjs/preact/issues/5118
	if (parentDom.nodeType == 9) {
		parentDom = parentDom.documentElement;
	}

	// @ts-expect-error
	let isHydrating = vnode && vnode._flags & MODE_HYDRATE;

	let deferred =
		isHydrating && renderOptions && renderOptions.deferHydration
			? renderOptions
			: NULL;

	// To be able to support calling `render()` multiple times on the same
	// DOM node, we need to obtain a reference to the previous tree. We do
	// this by assigning a new `_children` property to DOM nodes which points
	// to the last rendered tree. By default this property is not present, which
	// means that we are mounting a new tree for the first time.
	let oldVNode = isHydrating ? NULL : parentDom._children;

	parentDom._children = createVNode(Fragment, { children: [vnode] });

	// List of effects that need to be called after diffing.
	let commitQueue = [],
		refQueue = [];

	if (deferred) beginDeferredHydration(deferred);

	try {
		diff(
			parentDom,
			// Determine the new vnode tree and store it on the DOM element on
			// our custom `_children` property.
			parentDom._children,
			oldVNode || EMPTY_OBJ,
			EMPTY_OBJ,
			parentDom.namespaceURI,
			oldVNode
				? NULL
				: parentDom.firstChild
					? slice.call(parentDom.childNodes)
					: NULL,
			commitQueue,
			oldVNode ? oldVNode._dom : parentDom.firstChild,
			// @ts-expect-error we are doing a bit-wise operation so it's either 0 or true
			isHydrating,
			refQueue
		);
	} finally {
		if (deferred) finishDeferredHydration();
	}

	// Flush all queued effects
	commitRoot(commitQueue, parentDom._children, refQueue);

	// The live children are tracked on _children after diffing.
	parentDom._children.props.children = NULL;
}

/**
 * Update an existing DOM element with data from a Preact virtual node
 * @param {import('./internal').ComponentChild} vnode The virtual node to render
 * @param {import('./internal').PreactElement} parentDom The DOM element to update
 * @param {import('./internal').RenderOptions} [renderOptions] Optional render behaviour
 */
export function hydrate(vnode, parentDom, renderOptions) {
	// Only objects can carry the flag. Primitives (null, strings, numbers,
	// booleans) render into the existing DOM the same way hydrating would.
	if (vnode && typeof vnode == 'object') {
		// @ts-expect-error
		vnode._flags |= MODE_HYDRATE;
	}
	render(vnode, parentDom, renderOptions);
}
