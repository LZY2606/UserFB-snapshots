/*
* FocusBridge
*
* Adds a real DOM keyboard-focus layer on top of an EaselJS Stage without
* replacing the Stage/Container hit and event paths.
*
* The bridge keeps two identities apart:
*   - intent:    the registered object the caller/user wants to operate on
*                (an atomic item, which may currently be merged into a group)
*   - activeOwner: the registered owner record that currently receives
*                keyboard operation (the first mouseChildren=false / hitArea
*                boundary on the Stage->object path, or the object itself)
*
* Every registered object owns at most one persistent <button> proxy. Proxies
* are transparent, pointer-events:none and are placed with a position:fixed
* affine CSS transform that hugs the transformed registration rectangle,
* so rotation, skew, negative scale and registration points are preserved.
*
* The file follows the same classic-script / IIFE convention as the rest of
* the EaselJS sources and loads both in a browser via <script> tags and in the
* deterministic Node VM used by task_support/runtime.cjs.
*/

// namespace:
this.createjs = this.createjs || {};

(function() {
	"use strict";


// constructor:
	/**
	 * Creates a FocusBridge bound to an EaselJS Stage and a caller-provided
	 * empty DOM container. The bridge creates its own button proxies inside
	 * `host`; it never writes canvas graphics and never implements shape hit
	 * testing itself -- pointer targets continue to come from the Stage's own
	 * hit path.
	 *
	 * @class FocusBridge
	 * @constructor
	 * @param {createjs.Stage} stage The Stage whose display list is bridged.
	 * @param {HTMLElement} host An empty DOM element that owns the proxies.
	 **/
	function FocusBridge(stage, host) {
		if (!stage || !stage.canvas) {
			throw new Error("FocusBridge requires a createjs.Stage with a canvas");
		}
		if (!host) {
			throw new Error("FocusBridge requires a host DOM container");
		}

		// public-ish state (intentionally readable via snapshot())
		this.stage = stage;
		this.host = host;

		var doc = host.ownerDocument || (typeof document !== "undefined" ? document : null);
		this._doc = doc;

		// Registered entries keyed by object identity. `_order` holds the same
		// entries in first-registration order; re-registering updates config
		// but never moves an entry in this order.
		this._entries = new Map();
		this._order = [];
		this._seq = 0;

		// The two focus identities. Both are object references (or null).
		this._intent = null;
		this._activeOwner = null;

		// Latest publication (rich records used by sync/activate).
		this._records = [];
		this._recordByOwner = new Map();
		this._lastPublishedOwners = [];

		// Coalescing / reentrancy state. A sync requested while a coordination
		// pass is running only schedules a follow-up pass; the outermost sync
		// drains the queue synchronously so callers observe convergence.
		this._coordinating = false;
		this._queued = false;

		// True while *we* move DOM focus onto a proxy; the proxy's own focus
		// listener must not rewrite intent in that case (programmatic focus is
		// not a real Tab action).
		this._internalFocus = false;

		// True once an intent has ever been established. The very first sync
		// with no intent must not steal focus from the page.
		this._armed = false;

		// Activation window state used to decide whether a focus callback
		// explicitly redirected focus to another valid object.
		this._activating = false;
		this._redirected = false;

		this._disposed = false;

		// The canvas is the final focus fallback. Make it focusable.
		var canvas = stage.canvas;
		try {
			if (canvas.setAttribute) { canvas.setAttribute("tabindex", "0"); }
			if ("tabIndex" in canvas) { canvas.tabIndex = 0; }
		} catch (e) { /* ignore environments where the canvas is a stub */ }

		// Pointer intent source: the Stage's own bubbling mousedown event.
		// We only read event.target; hit resolution stays entirely in EaselJS.
		this._onStageMouseDown = this._handleStageMouseDown.bind(this);
		stage.addEventListener("mousedown", this._onStageMouseDown);
	}

	var p = FocusBridge.prototype;


// public API:
	/**
	 * Registers a display object for keyboard bridging.
	 *
	 * @method register
	 * @param {createjs.DisplayObject} object An object living under this Stage
	 *   (the Stage itself cannot be registered).
	 * @param {Object} options
	 * @param {String} options.label Non-empty accessible name for the proxy.
	 * @param {Object} options.rect Positive-width/height rectangle in the
	 *   object's local coordinates: {x, y, width, height}.
	 * @return {FocusBridge} this, for chaining.
	 **/
	p.register = function(object, options) {
		if (this._disposed) { return this; }
		if (!object || (typeof object !== "object" && typeof object !== "function")) {
			throw new TypeError("FocusBridge.register requires a display object");
		}
		if (object === this.stage) {
			throw new Error("FocusBridge does not register the Stage itself");
		}
		options = options || {};
		var label = options.label;
		if (typeof label !== "string" || label.trim().length === 0) {
			throw new TypeError("FocusBridge.register requires a non-empty label");
		}
		var rect = options.rect;
		if (!rect) {
			throw new TypeError("FocusBridge.register requires a rect");
		}
		var rx = Number(rect.x), ry = Number(rect.y);
		var rw = Number(rect.width), rh = Number(rect.height);
		if (!isFinite(rx) || !isFinite(ry) || !isFinite(rw) || !isFinite(rh) || !(rw > 0) || !(rh > 0)) {
			throw new TypeError("FocusBridge.register rect must have finite x/y and positive width/height");
		}
		var cleanRect = {x: rx, y: ry, width: rw, height: rh};

		var entry = this._entries.get(object);
		if (entry) {
			// Repeat registration updates configuration but preserves the
			// first-registration order and the persistent proxy node.
			entry.label = label;
			entry.rect = cleanRect;
			if (entry.el) { entry.el.setAttribute("aria-label", label); }
			return this;
		}

		entry = {
			object: object,
			label: label,
			rect: cleanRect,
			order: ++this._seq,
			el: null,
			handlers: null
		};
		this._entries.set(object, entry);
		this._order.push(entry);
		return this;
	};

	/**
	 * Removes a registration and its proxy (if any). The proxy node and its
	 * listeners are discarded. Returns true if the object was registered.
	 *
	 * @method unregister
	 * @param {createjs.DisplayObject} object
	 * @return {Boolean}
	 **/
	p.unregister = function(object) {
		var entry = this._entries.get(object);
		if (!entry) { return false; }
		this._entries.delete(object);
		var idx = this._order.indexOf(entry);
		if (idx >= 0) { this._order.splice(idx, 1); }
		this._removeProxy(entry);
		return true;
	};

	/**
	 * Re-evaluates the display tree, updates proxy geometry/order/attributes
	 * and reconciles DOM focus. Safe to call repeatedly; reentrant calls from
	 * within a coordination pass only schedule a follow-up pass.
	 *
	 * @method sync
	 * @return {FocusBridge} this
	 **/
	p.sync = function() {
		if (this._disposed) { return this; }
		if (this._coordinating) {
			this._queued = true;
			return this;
		}
		this._coordinating = true;
		try { this._pass(); } finally { this._coordinating = false; }

		// Drain coordination requests that were scheduled reentrantly (for
		// example by a focus callback). A finite cap keeps pathological
		// callback loops bounded; real mutations converge in one extra pass.
		var rounds = 0;
		while (this._queued && rounds < 64 && !this._disposed) {
			this._queued = false;
			rounds++;
			this._coordinating = true;
			try { this._pass(); } finally { this._coordinating = false; }
		}
		this._queued = false;
		return this;
	};

	/**
	 * Establishes `object` as the intent identity and moves DOM focus to the
	 * proxy of its current effective owner. Returns true when the object is
	 * registered, currently resolves to a valid owner proxy and that proxy
	 * received DOM focus; false for an unknown/invalid target.
	 *
	 * @method focus
	 * @param {createjs.DisplayObject} object A registered object.
	 * @return {Boolean}
	 **/
	p.focus = function(object) {
		if (this._disposed || object == null) { return false; }
		if (!this._entries.has(object)) { return false; }

		// Latest intent wins immediately; every downstream decision reads this
		// live value rather than a snapshot taken before a callback.
		this._intent = object;
		this._armed = true;
		// When invoked from a focus callback running inside activate's
		// pre-sync, an explicit focus() is a deliberate redirect to another
		// valid object (as opposed to the repair ring picking a fallback).
		if (this._activating) { this._redirected = true; }

		this.sync();

		// Re-confirm against the newest tree: a focus callback may have
		// re-parented, toggled mouseChildren, unregistered or redirected.
		var pub = this._buildPublication();
		var rec = this._recordForIntent(object, pub);
		if (!rec || this._doc.activeElement !== rec.el) {
			this.sync();
			pub = this._buildPublication();
			rec = this._recordForIntent(object, pub);
		}
		if (!rec) { return false; }

		this._focusEl(rec.el);
		return this._doc.activeElement === rec.el;
	};

	/**
	 * Dispatches exactly one bubbling EaselJS "click" on the final effective
	 * owner of the current intent. The click's stageX/stageY are the center
	 * of the owner's registered rect in Stage coordinates. When invoked from
	 * a proxy keydown handler the original DOM key event is passed as
	 * `nativeEvent`; a direct call leaves it null.
	 *
	 * @method activate
	 * @param {Event} [nativeEvent] The originating DOM key event, if any.
	 * @param {createjs.DisplayObject} [sourceObject] Internal: the registered
	 *   object whose proxy received the key event.
	 * @return {Boolean} True if a click was dispatched.
	 **/
	p.activate = function(nativeEvent, sourceObject) {
		if (this._disposed) { return false; }
		if (nativeEvent === undefined) { nativeEvent = null; }

		this._activating = true;
		this._redirected = false;
		var anchor = sourceObject || this._activeOwner || this._intent;

		try {
			// Complete focus synchronization before activating.
			this.sync();

			// Re-confirm the owner with the latest intent and tree, because
			// focus callbacks inside sync may have mutated everything.
			var pub = this._buildPublication();
			var rec = this._recordForIntent(this._intent, pub);
			if (!rec) {
				this.sync(); // repair focus (ring search / canvas fallback)
				pub = this._buildPublication();
				rec = this._recordForIntent(this._intent, pub);
			}
			if (!rec) { return false; }

			var anchorSurvives = !anchor ||
				rec.owner === anchor ||
				rec.members.indexOf(anchor) !== -1 ||
				(this._intent === anchor && rec.members.indexOf(anchor) !== -1);

			// The original intent died during synchronization and no callback
			// explicitly focused another valid object: repair only, never
			// click a fallback target.
			if (!anchorSurvives && !this._redirected) {
				return false;
			}

			this._focusEl(rec.el);

			var center = rec.centerStage;
			var evt = new createjs.MouseEvent(
				"click", true, false,
				center.x, center.y,
				nativeEvent,
				-1, true
			);
			rec.owner.dispatchEvent(evt);

			// Click callbacks may have removed/deleted objects; refresh
			// proxies and focus afterwards.
			this.sync();
			return true;
		} finally {
			this._activating = false;
			this._redirected = false;
		}
	};

	/**
	 * Returns a fresh publication of the valid owner records in first
	 * registration order, plus the current intent and activeOwner identities.
	 *
	 * Each record: { owner, members, label, corners }. `corners` holds four
	 * viewport (client) coordinates in TL, TR, BR, BL order as {x,y}.
	 *
	 * @method snapshot
	 * @return {Object}
	 **/
	p.snapshot = function() {
		var pub = this._buildPublication();
		var records = [];
		for (var i = 0; i < pub.length; i++) {
			var r = pub[i];
			var corners = [];
			for (var j = 0; j < r.corners.length; j++) {
				corners.push({x: r.corners[j].x, y: r.corners[j].y});
			}
			records.push({
				owner: r.owner,
				members: r.members.slice(),
				label: r.label,
				corners: corners
			});
		}
		return {
			records: records,
			intent: this._intent,
			activeOwner: this._activeOwner
		};
	};

	/**
	 * Removes every proxy and every listener created by this bridge. The
	 * bridge is inert afterwards: sync()/activate()/focus() are no-ops or
	 * false.
	 *
	 * @method dispose
	 **/
	p.dispose = function() {
		if (this._disposed) { return; }
		this._disposed = true;

		try { this.stage.removeEventListener("mousedown", this._onStageMouseDown); } catch (e) {}

		for (var i = 0; i < this._order.length; i++) {
			this._removeProxy(this._order[i]);
		}
		this._entries.clear();
		this._order.length = 0;
		this._records = [];
		this._recordByOwner = new Map();
		this._lastPublishedOwners = [];
		this._intent = null;
		this._activeOwner = null;
		this._armed = false;
	};


// private coordination:
	/**
	 * One coordination pass: rebuild the publication, reconcile DOM proxies
	 * and reconcile focus. Must not be entered recursively directly; sync()
	 * coalesces reentrant calls.
	 *
	 * @method _pass
	 * @protected
	 **/
	p._pass = function() {
		var pub = this._buildPublication();
		this._records = pub;
		this._recordByOwner = new Map();
		for (var i = 0; i < pub.length; i++) {
			this._recordByOwner.set(pub[i].owner, pub[i]);
		}
		this._reconcileDom(pub);
		this._reconcileFocus(pub);
		// Published order for the next repair ring search ("上次公布顺序").
		this._lastPublishedOwners = pub.map(function(r) { return r.owner; });
	};

	/**
	 * Pure tree analysis: groups registered objects into current owner
	 * records and computes viewport corners / CSS affine strings. Does not
	 * attach or focus anything (but lazily creates the persistent proxy
	 * node for an owner entry so the node identity is stable).
	 *
	 * @method _buildPublication
	 * @protected
	 * @return {Array<Object>} Rich owner records in owner registration order.
	 **/
	p._buildPublication = function() {
		var groups = new Map(); // owner object -> group

		for (var i = 0; i < this._order.length; i++) {
			var entry = this._order[i];
			var obj = entry.object;

			var chain = chainToStage(obj, this.stage);
			if (!chain || !pathValid(chain)) { continue; }
			var objMatrix = concatenatedMatrix(obj);
			if (!matrixUsable(objMatrix)) { continue; }

			var boundary = firstBoundary(chain);
			var owner = boundary || obj;

			// A proxy/record exists only when the effective owner is itself
			// registered. Other registered items in the subtree become members.
			var ownerEntry = this._entries.get(owner);
			if (!ownerEntry) { continue; }

			var group = groups.get(owner);
			if (!group) {
				group = {owner: owner, ownerEntry: ownerEntry, members: []};
				groups.set(owner, group);
			}
			// _order is registration order, so members inherit that order and
			// the owner itself is included when its own entry is processed.
			group.members.push(obj);
		}

		var list = [];
		groups.forEach(function(g) { list.push(g); });
		list.sort(function(a, b) { return a.ownerEntry.order - b.ownerEntry.order; });

		var view = this._viewportMapping();

		var result = [];
		for (var k = 0; k < list.length; k++) {
			var g = list[k];
			var ownerMatrix = concatenatedMatrix(g.owner);
			if (!matrixUsable(ownerMatrix)) { continue; }

			var rect = g.ownerEntry.rect;

			// Local rectangle corners in TL, TR, BR, BL order.
			var localCorners = [
				{x: rect.x, y: rect.y},
				{x: rect.x + rect.width, y: rect.y},
				{x: rect.x + rect.width, y: rect.y + rect.height},
				{x: rect.x, y: rect.y + rect.height}
			];

			var corners = [];
			for (var c = 0; c < 4; c++) {
				var stagePt = ownerMatrix.transformPoint(localCorners[c].x, localCorners[c].y, {});
				corners.push({
					x: view.left + stagePt.x * view.scaleX,
					y: view.top + stagePt.y * view.scaleY
				});
			}

			var centerLocal = {x: rect.x + rect.width / 2, y: rect.y + rect.height / 2};
			var centerStage = ownerMatrix.transformPoint(centerLocal.x, centerLocal.y, {});

			// CSS matrix for a button whose border box is rect.width x
			// rect.height with transform-origin 0 0. The CSS box origin
			// corresponds to the rect's (x,y), so compose:
			//   Q = S(canvas pixels -> viewport) * M(owner local -> stage)
			//       * T(rect.x, rect.y)
			var css = new createjs.Matrix2D(view.scaleX, 0, 0, view.scaleY, view.left, view.top);
			css.appendMatrix(ownerMatrix);
			css.append(1, 0, 0, 1, rect.x, rect.y);

			var el = g.ownerEntry.el;
			if (!el) { el = this._createProxy(g.ownerEntry); }

			result.push({
				owner: g.owner,
				ownerEntry: g.ownerEntry,
				members: g.members,
				label: g.ownerEntry.label,
				rect: rect,
				corners: corners,
				centerStage: {x: centerStage.x, y: centerStage.y},
				css: "matrix(" + fmt(css.a) + "," + fmt(css.b) + "," +
					fmt(css.c) + "," + fmt(css.d) + "," +
					fmt(css.tx) + "," + fmt(css.ty) + ")",
				cssMatrix: css,
				cssWidth: rect.width,
				cssHeight: rect.height,
				el: el
			});
		}
		return result;
	};

	/**
	 * Reads the canvas position/size and derives the axis-aligned mapping from
	 * canvas pixel coordinates to viewport (client) coordinates. The canvas
	 * itself is only ever CSS-scaled axis-aligned; page scroll is already
	 * reflected in getBoundingClientRect(). The host contributes no transform.
	 *
	 * @method _viewportMapping
	 * @protected
	 **/
	p._viewportMapping = function() {
		var canvas = this.stage.canvas;
		var cr = null;
		try { cr = canvas && canvas.getBoundingClientRect ? canvas.getBoundingClientRect() : null; }
		catch (e) { cr = null; }
		cr = cr || {};

		var left = isFinite(cr.left) ? cr.left : 0;
		var top = isFinite(cr.top) ? cr.top : 0;
		var pixelW = (isFinite(canvas.width) && canvas.width > 0) ? canvas.width
			: (isFinite(cr.width) && cr.width > 0 ? cr.width : 1);
		var pixelH = (isFinite(canvas.height) && canvas.height > 0) ? canvas.height
			: (isFinite(cr.height) && cr.height > 0 ? cr.height : 1);
		var cssW = (isFinite(cr.width) && cr.width > 0) ? cr.width : pixelW;
		var cssH = (isFinite(cr.height) && cr.height > 0) ? cr.height : pixelH;

		return {
			left: left,
			top: top,
			scaleX: cssW / pixelW,
			scaleY: cssH / pixelH
		};
	};

	/**
	 * Creates the single persistent button proxy for an entry and installs
	 * exactly one keydown and one focus listener.
	 *
	 * @method _createProxy
	 * @protected
	 **/
	p._createProxy = function(entry) {
		var doc = this._doc || (typeof document !== "undefined" ? document : null);
		var el = doc.createElement("button");
		el.type = "button";
		try {
			el.setAttribute("type", "button");
			el.setAttribute("tabindex", "0");
			el.setAttribute("aria-label", entry.label);
		} catch (e) {
			el.tabIndex = 0;
		}
		el.tabIndex = 0;

		var self = this;
		var onKeyDown = function(ev) { self._onProxyKeyDown(entry, ev); };
		var onFocus = function() { self._onProxyFocus(entry); };
		el.addEventListener("keydown", onKeyDown);
		el.addEventListener("focus", onFocus);

		entry.el = el;
		entry.handlers = {keydown: onKeyDown, focus: onFocus};
		return el;
	};

	/**
	 * Writes geometry/accessibility styles for one record proxy and keeps the
	 * attached DOM order equal to owner registration order.
	 *
	 * @method _reconcileDom
	 * @protected
	 **/
	p._reconcileDom = function(pub) {
		var activeEls = new Set();
		for (var i = 0; i < pub.length; i++) {
			var r = pub[i];
			activeEls.add(r.el);
			this._applyProxyStyle(r);
			// Appending in publication (owner registration) order moves each
			// node to the end, so the final child order matches that order,
			// including nodes that were already attached from a previous pass.
			this.host.appendChild(r.el);
		}
		// Merged-away / invalid proxies leave the host but are retained on
		// their entries so a later re-appearance reuses the same node.
		for (var j = 0; j < this._order.length; j++) {
			var entry = this._order[j];
			if (entry.el && !activeEls.has(entry.el) && entry.el.parentNode) {
				entry.el.remove();
			}
		}
	};

	p._applyProxyStyle = function(r) {
		var el = r.el;
		var s = el.style || (el.style = {});
		s.position = "fixed";
		s.left = "0px";
		s.top = "0px";
		s.right = "auto";
		s.bottom = "auto";
		s.margin = "0px";
		s.padding = "0px";
		s.border = "0px";
		s.boxSizing = "border-box";
		s.width = r.cssWidth + "px";
		s.height = r.cssHeight + "px";
		s.transformOrigin = "0 0";
		s.transform = r.css;
		s.background = "transparent";
		s.backgroundColor = "transparent";
		s.pointerEvents = "none";
		s.zIndex = "10";
		try {
			el.setAttribute("tabindex", "0");
			el.setAttribute("aria-label", r.label);
		} catch (e) {}
		el.tabIndex = 0;
	};

	/**
	 * Reconciles DOM focus with the current intent/activeOwner identities.
	 *
	 * @method _reconcileFocus
	 * @protected
	 **/
	p._reconcileFocus = function(pub) {
		var rec = this._recordForIntent(this._intent, pub);
		if (this._intent != null && rec) {
			// Normal path: intent (possibly an atomic merged member) maps to
			// its current owner record; focus that owner's proxy.
			this._activeOwner = rec.owner;
			this._focusEl(rec.el);
			return;
		}

		// No intent has ever been established: the first sync must not grab
		// focus (e.g. it runs during page startup).
		if (!this._armed) { return; }

		// The current identity vanished (object deleted/unregistered or became
		// invalid). Recover from the old activeOwner using the last published
		// order, scanning successors once around the cycle.
		var candidate = this._findRepairCandidate(pub);
		if (candidate) {
			this._intent = candidate.owner;
			this._activeOwner = candidate.owner;
			this._focusEl(candidate.el);
		} else {
			this._intent = null;
			this._activeOwner = null;
			this._armed = false;
			this._focusCanvas();
		}
	};

	p._findRepairCandidate = function(pub) {
		var order = this._lastPublishedOwners.length ? this._lastPublishedOwners
			: pub.map(function(r) { return r.owner; });
		var n = order.length;
		if (n === 0) {
			for (var i = 0; i < pub.length; i++) {
				if (this._recordByOwner.has(pub[i].owner)) { return pub[i]; }
			}
			return null;
		}
		var start = this._activeOwner ? order.indexOf(this._activeOwner) : -1;
		for (var k = 1; k <= n; k++) {
			var idx = (((start + k) % n) + n) % n;
			var owner = order[idx];
			var rec = this._recordByOwner.get(owner);
			if (rec) { return rec; }
		}
		return null;
	};

	p._recordForIntent = function(intent, pub) {
		if (intent == null) { return null; }
		for (var i = 0; i < pub.length; i++) {
			var r = pub[i];
			if (r.owner === intent) { return r; }
			if (r.members.indexOf(intent) !== -1) { return r; }
		}
		return null;
	};

	p._focusEl = function(el) {
		if (!el || !this._doc) { return; }
		if (this._doc.activeElement === el) { return; }
		this._internalFocus = true;
		try {
			if (typeof el.focus === "function") { el.focus(); }
		} catch (e) { /* stub DOM */ }
		this._internalFocus = false;
	};

	p._focusCanvas = function() {
		var canvas = this.stage.canvas;
		if (!canvas || !this._doc) { return; }
		try { if (canvas.setAttribute) { canvas.setAttribute("tabindex", "0"); } } catch (e) {}
		if (this._doc.activeElement !== canvas && typeof canvas.focus === "function") {
			try { canvas.focus(); } catch (e) {}
		}
	};

	/**
	 * Stage bubbling mousedown entry point. Maps the original EaselJS event
	 * target to the currently registered owner; targets outside the registry
	 * never steal focus.
	 *
	 * @method _handleStageMouseDown
	 * @protected
	 **/
	p._handleStageMouseDown = function(evt) {
		if (this._disposed || !evt) { return; }
		var owner = this._mapTargetToRegisteredOwner(evt.target);
		if (!owner) { return; }
		this._intent = owner;
		this._armed = true;
		this.sync();
	};

	/**
	 * Maps a real Stage hit target to a registered owner identity using the
	 * same boundary rule as publication (never a bounding-box guess).
	 *
	 * @method _mapTargetToRegisteredOwner
	 * @protected
	 **/
	p._mapTargetToRegisteredOwner = function(target) {
		if (!target || target === this.stage) { return null; }
		var chain = chainToStage(target, this.stage);
		if (!chain) { return null; }

		var boundary = firstBoundary(chain);
		var owner = boundary || target;

		var ownerEntry = this._entries.get(owner);
		if (ownerEntry && isValidRegisteredObject(owner, this.stage)) {
			return owner;
		}

		// No aggregation boundary on the path: an unregistered hit leaf may
		// still sit inside a registered plain container that is its own owner.
		if (!boundary) {
			for (var i = chain.length - 1; i >= 1; i--) {
				var n = chain[i];
				if (this._entries.has(n) && isValidRegisteredObject(n, this.stage)) {
					var nChain = chainToStage(n, this.stage);
					if (nChain && !firstBoundary(nChain)) { return n; }
				}
			}
		}
		return null;
	};

	p._onProxyKeyDown = function(entry, ev) {
		if (this._disposed || !ev) { return; }
		var key = ev.key;
		var keyCode = ev.keyCode;
		var isEnter = key === "Enter" || keyCode === 13;
		var isSpace = key === " " || key === "Spacebar" || keyCode === 32;
		if (!isEnter && !isSpace) { return; }
		// Suppress the browser's native button activation; we dispatch exactly
		// one EaselJS click ourselves.
		if (typeof ev.preventDefault === "function") { ev.preventDefault(); }
		this.activate(ev, entry.object);
	};

	p._onProxyFocus = function(entry) {
		if (this._disposed || this._internalFocus) { return; }
		// A genuine DOM focus (Tab, or direct proxy.focus()/focus event) makes
		// this proxy's owner the intent identity.
		this._intent = entry.object;
		this._armed = true;
		this._activeOwner = entry.object;
		if (this._activating) { this._redirected = true; }
	};

	p._removeProxy = function(entry) {
		if (!entry || !entry.el) { return; }
		if (entry.handlers) {
			try {
				entry.el.removeEventListener("keydown", entry.handlers.keydown);
				entry.el.removeEventListener("focus", entry.handlers.focus);
			} catch (e) {}
		}
		try { if (typeof entry.el.remove === "function") { entry.el.remove(); } } catch (e) {}
		entry.el = null;
		entry.handlers = null;
	};


// tree / geometry helpers (module-private):
	function chainToStage(obj, stage) {
		var chain = [];
		var cur = obj;
		var guard = 0;
		while (cur) {
			chain.push(cur);
			if (cur === stage) { return chain.reverse(); }
			cur = cur.parent;
			if (++guard > 100000) { return null; } // defensive against cycles
		}
		return null; // detached / rooted at another Stage
	}

	function pathValid(chain) {
		for (var i = 0; i < chain.length; i++) {
			var n = chain[i];
			if (!n.visible) { return false; }
			if (!(n.alpha > 0)) { return false; } // alpha <= 0 or non-numeric
			if (n.mouseEnabled === false) { return false; }
		}
		return true;
	}

	function concatenatedMatrix(obj) {
		return obj.getConcatenatedMatrix(new createjs.Matrix2D());
	}

	function matrixUsable(m) {
		if (!m) { return false; }
		if (![m.a, m.b, m.c, m.d, m.tx, m.ty].every(isFiniteNumber)) { return false; }
		var det = m.a * m.d - m.b * m.c;
		return isFiniteNumber(det) && det !== 0; // non-invertible branches excluded
	}

	function isFiniteNumber(v) { return typeof v === "number" && isFinite(v); }

	// First Container on the Stage->object path (excluding the Stage itself)
	// that aggregates its subtree: mouseChildren=false or a non-null hitArea.
	function firstBoundary(chain) {
		for (var i = 1; i < chain.length; i++) {
			var n = chain[i];
			if (n instanceof createjs.Container && (n.mouseChildren === false || n.hitArea != null)) {
				return n;
			}
		}
		return null;
	}

	function isValidRegisteredObject(obj, stage) {
		var chain = chainToStage(obj, stage);
		if (!chain || !pathValid(chain)) { return false; }
		return matrixUsable(concatenatedMatrix(obj));
	}

	function fmt(n) {
		if (!isFinite(n) || Math.abs(n) < 1e-12) { return "0"; }
		return String(+n.toFixed(9));
	}


	createjs.FocusBridge = FocusBridge;
}());
