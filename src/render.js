import { EMPTY_OBJ, MODE_HYDRATE, NULL } from './constants';
import { commitRoot, diff } from './diff/index';
import { diffChildren } from './diff/children';
import { setProperty } from './diff/props';
import { createVNode, Fragment } from './create-element';
import { beginDeferral, endDeferral, setBoundaryHydrator } from './defer';
import options from './options';
import { slice } from './util';

/**
 * Render a Preact virtual node into a DOM element
 * @param {import('./internal').ComponentChild} vnode The virtual node to render
 * @param {import('./internal').PreactElement} parentDom The DOM element to render into
 */
export function render(vnode, parentDom) {
	if (options._root) options._root(vnode, parentDom);

	// https://github.com/preactjs/preact/issues/3794
	// https://github.com/preactjs/preact/issues/5118
	if (parentDom.nodeType == 9) {
		parentDom = parentDom.documentElement;
	}

	// @ts-expect-error
	let isHydrating = vnode && vnode._flags & MODE_HYDRATE;

	// Deferred hydration is only ever on for a hydration pass that opted into
	// it. A plain `render()` always diffs everything.
	let deferred = isHydrating && parentDom._defer;
	if (deferred) {
		parentDom._defer = NULL;
		beginDeferral();
	}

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

	// Flush all queued effects
	commitRoot(commitQueue, parentDom._children, refQueue);

	// The live children are tracked on _children after diffing.
	parentDom._children.props.children = NULL;

	if (deferred) endDeferral();
}

/**
 * Update an existing DOM element with data from a Preact virtual node
 * @param {import('./internal').ComponentChild} vnode The virtual node to render
 * @param {import('./internal').PreactElement} parentDom The DOM element to update
 * @param {{ defer?: 'interaction' }} [opts] Optional behaviour. `defer: 'interaction'`
 * leaves subtrees marked `hydrateOnInteraction` (or `data-hydrate="interaction"`)
 * on their server HTML until the first click or input inside them.
 */
export function hydrate(vnode, parentDom, opts) {
	// Only objects can carry the flag. Primitives (null, strings, numbers,
	// booleans) render into the existing DOM the same way hydrating would.
	if (vnode && typeof vnode == 'object') {
		// @ts-expect-error
		vnode._flags |= MODE_HYDRATE;
	}
	if (opts && opts.defer == 'interaction') {
		parentDom._defer = 'interaction';
	}
	render(vnode, parentDom);
}

/**
 * Hydrate a deferred boundary in place: attach the handlers its own element
 * declares, then diff the children it owns from the server HTML. The element
 * and the tree around it are left untouched.
 * @param {import('./defer').DeferredBoundary} record
 */
function hydrateDeferredBoundary(record) {
	const vnode = record.vnode;
	const dom = record.dom;
	const commitQueue = [],
		refQueue = [];

	// The element itself was never diffed, so its event props have to be
	// attached now. They were deliberately left off: a listener attached before
	// the first interaction would fire during the native dispatch and again on
	// replay.
	const props = vnode.props;
	for (let name in props) {
		if (name[0] == 'o' && name[1] == 'n' && typeof props[name] == 'function') {
			setProperty(dom, name, props[name], NULL, record.namespace);
		}
	}

	vnode._dom = dom;
	vnode._children = NULL;

	diffChildren(
		dom,
		props.children,
		vnode,
		EMPTY_OBJ,
		record.globalContext,
		record.namespace,
		slice.call(dom.childNodes),
		commitQueue,
		dom.firstChild,
		MODE_HYDRATE,
		refQueue
	);

	record.vnode = vnode;
	record.dom = vnode._dom = dom;
	vnode._defer = record;
	commitRoot(commitQueue, vnode, refQueue);
}

setBoundaryHydrator(hydrateDeferredBoundary);
