/*
* SelectionDrag
* Visit http://createjs.com/ for documentation, updates and examples.
*
* Copyright (c) 2010 gskinner.com, inc.
*
* Permission is hereby granted, free of charge, to any person
* obtaining a copy of this software and associated documentation
* files (the "Software"), to deal in the Software without
* restriction, including without limitation the rights to use,
* copy, modify, merge, publish, distribute, sublicense, and/or sell
* copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following
* conditions:
*
* The above copyright notice and this permission notice shall be
* included in all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
* OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
* NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
* HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
* WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
* OTHER DEALINGS IN THE SOFTWARE.
*/

/**
 * @module EaselJS
 */

// namespace:
this.createjs = this.createjs||{};

(function() {
	"use strict";

	var FEATURES = ["min", "center", "max"];

// constructor:
	/**
	 * Creates a selection drag controller for an editor canvas. The controller listens for bubbling
	 * `mousedown`, `pressmove` and `pressup` events on the supplied {{#crossLink "Stage"}}{{/crossLink}},
	 * moves the configured selection in canvas space and snaps the frozen selection bounds to frozen
	 * guide bounds along each axis. A completed gesture is committed as a single undo entry.
	 *
	 * @class SelectionDrag
	 * @param {Stage} stage The stage that receives the pointer events.
	 * @param {Object} [options] Options object.
	 * @param {Number} [options.capture=4] Snap capture distance in canvas pixels.
	 * @param {Number} [options.release=9] Distance in canvas pixels at which an active lock is released.
	 * @constructor
	 **/
	function SelectionDrag(stage, options) {
		if (!(this instanceof SelectionDrag)) { return new SelectionDrag(stage, options); }
		if (!stage || typeof stage.addEventListener !== "function") {
			throw new RangeError("SelectionDrag requires a Stage");
		}
		options = options || {};
		var capture = options.capture == null ? 4 : options.capture;
		var release = options.release == null ? 9 : options.release;
		if (typeof capture !== "number" || typeof release !== "number" ||
			!isFinite(capture) || !isFinite(release) || capture < 0 || release <= capture) {
			throw new RangeError("SelectionDrag requires 0 <= capture < release");
		}

		this.stage = stage;
		this.capture = capture;
		this.release = release;

		this._selection = [];
		this._guides = [];
		this._undoStack = [];
		this._redoStack = [];
		this._active = false;
		this._disposed = false;
		this._pointerID = null;
		this._press = null;
		this._delta = {x: 0, y: 0};
		this._locks = {x: null, y: null};

		this._handlers = {
			mousedown: this._handleMouseDown.bind(this),
			pressmove: this._handlePressMove.bind(this),
			pressup: this._handlePressUp.bind(this)
		};
		for (var type in this._handlers) {
			stage.addEventListener(type, this._handlers[type]);
		}

		this._keyHandler = this._handleKeyDown.bind(this);
		this._keyDocument = null;
		this._attachKeyListener();
	}
	var p = SelectionDrag.prototype;


// public methods:
	/**
	 * Replaces the current selection. Duplicate objects are removed, and when an ancestor and one of its
	 * descendants are both supplied only the ancestor is retained. If a gesture is active it is cancelled
	 * (restoring the press snapshot) before the new selection is applied.
	 *
	 * @method setSelection
	 * @param {DisplayObject[]} objects The objects that make up the selection.
	 * @return {SelectionDrag} This instance. Useful for chaining.
	 * @chainable
	 **/
	p.setSelection = function(objects) {
		if (this._active) { this.cancel(); }
		this._selection = this._dedupeSelection(this._normalizeList(arguments.length > 1 ? arguments : objects));
		return this;
	};

	/**
	 * Replaces the current guide list. Duplicate guide objects are removed while preserving the supplied
	 * order. If a gesture is active it is cancelled (restoring the press snapshot) before the new guides
	 * are applied.
	 *
	 * @method setGuides
	 * @param {DisplayObject[]} objects The guide objects.
	 * @return {SelectionDrag} This instance. Useful for chaining.
	 * @chainable
	 **/
	p.setGuides = function(objects) {
		if (this._active) { this.cancel(); }
		var guides = this._normalizeList(arguments.length > 1 ? arguments : objects), result = [];
		for (var i=0; i<guides.length; i++) {
			if (guides[i] && result.indexOf(guides[i]) < 0) { result.push(guides[i]); }
		}
		this._guides = result;
		return this;
	};

	/**
	 * Returns a plain object describing the controller state. `delta` and `locks` are zero/null when no
	 * gesture is active. A lock contains the guide object and the matched feature names (`min`, `center`,
	 * or `max`) for both the guide and the selection.
	 *
	 * @method snapshot
	 * @return {Object} A snapshot of the controller state.
	 **/
	p.snapshot = function() {
		var locks = {x: null, y: null};
		if (this._active && this._press) {
			locks.x = this._lockSnapshot(this._locks.x);
			locks.y = this._lockSnapshot(this._locks.y);
			return {
				active: true,
				delta: {x: this._delta.x, y: this._delta.y},
				locks: locks,
				undoDepth: this._undoStack.length,
				redoDepth: this._redoStack.length
			};
		}
		return {
			active: false,
			delta: {x: 0, y: 0},
			locks: locks,
			undoDepth: this._undoStack.length,
			redoDepth: this._redoStack.length
		};
	};

	/**
	 * Cancels the active gesture, restoring every selected object to its press snapshot. The cancellation
	 * is not added to the undo history. If no gesture is active this method does nothing.
	 *
	 * @method cancel
	 * @return {SelectionDrag} This instance.
	 * @chainable
	 **/
	p.cancel = function() {
		if (!this._active || !this._press) { return this; }
		var entries = this._press.entries;
		for (var i=0; i<entries.length; i++) {
			this._restoreEntry(entries[i], entries[i].before);
		}
		this._clearGesture();
		return this;
	};

	/**
	 * Cancels any active gesture, then reverts all objects affected by the most recent committed gesture.
	 *
	 * @method undo
	 * @return {Boolean} true if an entry was reverted, false if the undo stack was empty.
	 **/
	p.undo = function() {
		this.cancel();
		if (!this._undoStack.length) { return false; }
		var entry = this._undoStack.pop();
		for (var i=0; i<entry.objects.length; i++) {
			this._restoreEntry(entry.objects[i], entry.objects[i].before);
		}
		this._redoStack.push(entry);
		return true;
	};

	/**
	 * Cancels any active gesture, then re-applies all objects affected by the most recently undone gesture.
	 *
	 * @method redo
	 * @return {Boolean} true if an entry was re-applied, false if the redo stack was empty.
	 **/
	p.redo = function() {
		this.cancel();
		if (!this._redoStack.length) { return false; }
		var entry = this._redoStack.pop();
		for (var i=0; i<entry.objects.length; i++) {
			this._restoreEntry(entry.objects[i], entry.objects[i].after);
		}
		this._undoStack.push(entry);
		return true;
	};

	/**
	 * Removes the controller's stage and document listeners. If a gesture is active it is cancelled first.
	 * After disposal the controller no longer responds to pointer or keyboard events.
	 *
	 * @method dispose
	 **/
	p.dispose = function() {
		if (this._disposed) { return; }
		this.cancel();
		for (var type in this._handlers) {
			this.stage.removeEventListener(type, this._handlers[type]);
		}
		this._detachKeyListener();
		this._disposed = true;
	};


// private methods:
	/**
	 * Normalizes an explicit array or an arguments list into a plain array.
	 * @method _normalizeList
	 * @param {Array} list
	 * @return {Array}
	 * @protected
	 **/
	p._normalizeList = function(list) {
		if (!list) { return []; }
		if (typeof list === "string" || typeof list.length !== "number") { return [list]; }
		return Array.prototype.slice.call(list);
	};

	/**
	 * @method _dedupeSelection
	 * @param {DisplayObject[]} objects
	 * @return {DisplayObject[]}
	 * @protected
	 **/
	p._dedupeSelection = function(objects) {
		var result = [];
		for (var i=0; i<objects.length; i++) {
			var obj = objects[i];
			if (!obj || result.indexOf(obj) >= 0) { continue; }
			var parent = obj.parent, skip = false;
			while (parent) {
				if (objects.indexOf(parent) >= 0) { skip = true; break; }
				parent = parent.parent;
			}
			if (!skip) { result.push(obj); }
		}
		return result;
	};

	/**
	 * @method _handleMouseDown
	 * @param {MouseEvent} evt
	 * @protected
	 **/
	p._handleMouseDown = function(evt) {
		if (this._disposed || this._active) { return; }
		this._attachKeyListener();
		var selection = this._selection;
		if (!evt || !selection.length || !this._isInSelectionSubtree(evt.target, selection)) { return; }
		this._beginGesture(evt);
	};

	/**
	 * Indicates whether target is one of the selected objects or a descendant of one.
	 * @method _isInSelectionSubtree
	 * @param {DisplayObject} target
	 * @param {DisplayObject[]} selection
	 * @return {Boolean}
	 * @protected
	 **/
	p._isInSelectionSubtree = function(target, selection) {
		if (!target) { return false; }
		var o = target;
		while (o) {
			if (selection.indexOf(o) >= 0) { return true; }
			o = o.parent;
		}
		return false;
	};

	/**
	 * Validates the press, freezes the selection and guide canvas bounds, and stores the gesture snapshot.
	 * All validation happens before any controller state or object transform is changed.
	 *
	 * @method _beginGesture
	 * @param {MouseEvent} evt
	 * @protected
	 **/
	p._beginGesture = function(evt) {
		var selection = this._selection, stage = this.stage;
		var entries = [], minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;

		// The selection must consist of display objects that have a parent to move within. Objects
		// that are not on this stage cannot be dragged, so the gesture simply does not start.
		for (var s=0; s<selection.length; s++) {
			var root = selection[s];
			if (!root || typeof root.getBounds !== "function" || typeof root.getConcatenatedMatrix !== "function") {
				throw new RangeError("SelectionDrag requires display objects with bounds");
			}
			if (!root.parent || !this._isOnStage(root, stage)) { return; }
		}

		for (var i=0; i<selection.length; i++) {
			var obj = selection[i];
			var bounds;
			try { bounds = obj.getBounds(); }
			catch (err) { throw new RangeError("SelectionDrag requires finite bounds for the selection"); }
			if (!bounds || !this._isFiniteNumber(bounds.x) || !this._isFiniteNumber(bounds.y) ||
				!this._isFiniteNumber(bounds.width) || !this._isFiniteNumber(bounds.height)) {
				throw new RangeError("SelectionDrag requires finite bounds for the selection");
			}
			var matrix;
			try { matrix = obj.getConcatenatedMatrix(); }
			catch (err) { throw new RangeError("SelectionDrag requires a finite, invertible selection transform"); }
			if (!this._isFiniteMatrix(matrix) || !this._isInvertible(matrix)) {
				throw new RangeError("SelectionDrag requires a finite, invertible selection transform");
			}
			var rect = this._canvasBounds(bounds, matrix);
			if (!rect) {
				throw new RangeError("SelectionDrag requires finite selection bounds on the canvas");
			}
			minX = Math.min(minX, rect.x); minY = Math.min(minY, rect.y);
			maxX = Math.max(maxX, rect.x + rect.width); maxY = Math.max(maxY, rect.y + rect.height);

			var parent = obj.parent;
			var parentMatrix;
			try { parentMatrix = parent.getConcatenatedMatrix(); }
			catch (err) { throw new RangeError("SelectionDrag requires a finite, invertible parent transform"); }
			if (!this._isFiniteMatrix(parentMatrix) || !this._isInvertible(parentMatrix)) {
				throw new RangeError("SelectionDrag requires a finite, invertible parent transform");
			}
			var parentInverse = parentMatrix.invert();
			if (!this._isFiniteMatrix(parentInverse)) {
				throw new RangeError("SelectionDrag requires a finite, invertible parent transform");
			}
			var mode = obj.transformMatrix ? "matrix" : "props";
			var before;
			if (mode === "matrix") {
				if (!this._isFiniteNumber(obj.transformMatrix.tx) || !this._isFiniteNumber(obj.transformMatrix.ty)) {
					throw new RangeError("SelectionDrag requires a finite, invertible selection transform");
				}
				before = {tx: obj.transformMatrix.tx, ty: obj.transformMatrix.ty};
			} else {
				if (!this._isFiniteNumber(obj.x) || !this._isFiniteNumber(obj.y)) {
					throw new RangeError("SelectionDrag requires finite position properties");
				}
				before = {x: obj.x, y: obj.y};
			}
			entries.push({
				object: obj,
				mode: mode,
				before: before,
				parentInverse: parentInverse
			});
		}

		var startX = evt.stageX, startY = evt.stageY;
		if (!this._isFiniteNumber(startX) || !this._isFiniteNumber(startY)) {
			throw new RangeError("SelectionDrag requires finite stage coordinates");
		}

		var guides = [];
		for (var j=0; j<this._guides.length; j++) {
			var guide = this._guides[j];
			var guideRect = this._validGuideRect(guide, selection);
			if (!guideRect) { continue; }
			guides.push({
				object: guide,
				features: {
					x: [guideRect.x, guideRect.x + guideRect.width*0.5, guideRect.x + guideRect.width],
					y: [guideRect.y, guideRect.y + guideRect.height*0.5, guideRect.y + guideRect.height]
				}
			});
		}

		this._press = {
			startX: startX,
			startY: startY,
			box: {x: minX, y: minY, width: maxX - minX, height: maxY - minY},
			guides: guides,
			entries: entries
		};
		this._pointerID = evt.pointerID;
		this._delta = {x: 0, y: 0};
		this._locks = {x: null, y: null};
		this._active = true;
	};

	/**
	 * @method _handlePressMove
	 * @param {MouseEvent} evt
	 * @protected
	 **/
	p._handlePressMove = function(evt) {
		if (this._disposed || !this._active || !this._press) { return; }
		if (evt.pointerID !== this._pointerID) { return; }
		var rawX = evt.stageX - this._press.startX;
		var rawY = evt.stageY - this._press.startY;
		if (!this._isFiniteNumber(rawX) || !this._isFiniteNumber(rawY)) { return; }

		var box = this._press.box, guides = this._press.guides;
		var selX = [box.x, box.x + box.width*0.5, box.x + box.width];
		var selY = [box.y, box.y + box.height*0.5, box.y + box.height];
		var xResult = this._resolveAxis("x", rawX, selX, guides);
		var yResult = this._resolveAxis("y", rawY, selY, guides);

		this._locks.x = xResult.lock;
		this._locks.y = yResult.lock;
		this._delta = {x: xResult.delta, y: yResult.delta};
		this._applyDelta(this._delta.x, this._delta.y);
	};

	/**
	 * Resolves the applied canvas delta for one axis, respecting capture, lock retention and release.
	 * @method _resolveAxis
	 * @param {String} axis
	 * @param {Number} rawDelta
	 * @param {Number[]} selectionFeatures
	 * @param {Object[]} guides
	 * @return {Object} {delta, lock}
	 * @protected
	 **/
	p._resolveAxis = function(axis, rawDelta, selectionFeatures, guides) {
		var lock = this._locks[axis];
		if (lock) {
			var distance = Math.abs(selectionFeatures[lock.selectionIndex] + rawDelta - lock.guideValue);
			if (distance <= this.release) {
				// Keep the same feature pair while inside the release distance. The selection stays
				// pinned to the frozen guide line, so its snapped delta remains constant.
				return {delta: lock.guideValue - selectionFeatures[lock.selectionIndex], lock: lock};
			}
		}
		// Lock released (or none): search for the best candidate in guide order, guide feature order,
		// and selection feature order. The first candidate wins ties.
		var best = null;
		for (var gi=0; gi<guides.length; gi++) {
			var guideFeatures = guides[gi].features[axis];
			for (var gfi=0; gfi<FEATURES.length; gfi++) {
				var guideValue = guideFeatures[gfi];
				for (var sfi=0; sfi<FEATURES.length; sfi++) {
					var selectionValue = selectionFeatures[sfi] + rawDelta;
					var correction = guideValue - selectionValue;
					var abs = Math.abs(correction);
					if (abs <= this.capture && (!best || abs < best.abs)) {
						best = {
							abs: abs,
							guide: guides[gi].object,
							guideIndex: gi,
							guideFeature: gfi,
							selectionFeature: sfi,
							guideValue: guideValue,
							selectionValue: selectionFeatures[sfi],
							delta: correction + rawDelta
						};
					}
				}
			}
		}
		if (!best) { return {delta: rawDelta, lock: null}; }
		return {
			delta: best.delta,
			lock: {
				guide: best.guide,
				guideIndex: best.guideIndex,
				guideFeature: FEATURES[best.guideFeature],
				selectionFeature: FEATURES[best.selectionFeature],
				selectionIndex: best.selectionFeature,
				guideValue: best.guideValue,
				selectionValue: best.selectionValue
			}
		};
	};

	/**
	 * Applies the canvas delta to every selected root. The delta is converted into each object's parent
	 * space, so a single canvas displacement is seen by the whole selection. Property transforms change
	 * only x/y; transformMatrix transforms change only their tx/ty.
	 *
	 * @method _applyDelta
	 * @param {Number} dx
	 * @param {Number} dy
	 * @protected
	 **/
	p._applyDelta = function(dx, dy) {
		var entries = this._press.entries;
		for (var i=0; i<entries.length; i++) {
			var entry = entries[i], inv = entry.parentInverse;
			var localX = inv.a*dx + inv.c*dy;
			var localY = inv.b*dx + inv.d*dy;
			if (entry.mode === "matrix") {
				var matrix = entry.object.transformMatrix;
				matrix.tx = entry.before.tx + localX;
				matrix.ty = entry.before.ty + localY;
			} else {
				entry.object.x = entry.before.x + localX;
				entry.object.y = entry.before.y + localY;
			}
		}
	};

	/**
	 * @method _handlePressUp
	 * @param {MouseEvent} evt
	 * @protected
	 **/
	p._handlePressUp = function(evt) {
		if (this._disposed || !this._active || !this._press) { return; }
		if (evt.pointerID !== this._pointerID) { return; }
		var objects = [], changed = false;
		var entries = this._press.entries;
		for (var i=0; i<entries.length; i++) {
			var entry = entries[i];
			var after = (entry.mode === "matrix")
				? {tx: entry.object.transformMatrix.tx, ty: entry.object.transformMatrix.ty}
				: {x: entry.object.x, y: entry.object.y};
			if (after.x !== entry.before.x || after.y !== entry.before.y ||
				after.tx !== entry.before.tx || after.ty !== entry.before.ty) { changed = true; }
			objects.push({
				object: entry.object,
				mode: entry.mode,
				before: entry.before,
				after: after
			});
		}
		if (changed) {
			this._undoStack.push({objects: objects});
			this._redoStack.length = 0;
		}
		this._clearGesture();
	};

	/**
	 * @method _clearGesture
	 * @protected
	 **/
	p._clearGesture = function() {
		this._active = false;
		this._pointerID = null;
		this._press = null;
		this._delta = {x: 0, y: 0};
		this._locks = {x: null, y: null};
	};

	/**
	 * @method _lockSnapshot
	 * @param {Object} lock
	 * @return {Object|null}
	 * @protected
	 **/
	p._lockSnapshot = function(lock) {
		if (!lock) { return null; }
		return {
			guide: lock.guide,
			guideFeature: lock.guideFeature,
			selectionFeature: lock.selectionFeature
		};
	};

	/**
	 * @method _restoreEntry
	 * @param {Object} entry
	 * @param {Object} values
	 * @protected
	 **/
	p._restoreEntry = function(entry, values) {
		var obj = entry.object;
		if (entry.mode === "matrix") {
			var matrix = obj.transformMatrix;
			if (matrix) { matrix.tx = values.tx; matrix.ty = values.ty; }
		} else {
			obj.x = values.x; obj.y = values.y;
		}
	};

	/**
	 * Returns a valid guide rectangle in canvas coordinates, or null when the guide should be skipped.
	 * Invalid bounds, non-finite transforms and non-invertible transforms are ignored.
	 *
	 * @method _validGuideRect
	 * @param {DisplayObject} guide
	 * @param {DisplayObject[]} selection
	 * @return {Object|null}
	 * @protected
	 **/
	p._validGuideRect = function(guide, selection) {
		if (!guide || typeof guide.getBounds !== "function" || typeof guide.getConcatenatedMatrix !== "function") { return null; }
		if (!this._isOnStage(guide, this.stage)) { return null; }
		if (!this._isGuideVisible(guide)) { return null; }
		for (var i=0; i<selection.length; i++) {
			if (this._isAncestorOrSelf(selection[i], guide) || this._isAncestorOrSelf(guide, selection[i])) {
				return null;
			}
		}
		// The guide must not be a descendant of the selection, which also covers guide === selection.
		var bounds;
		try { bounds = guide.getBounds(); } catch (err) { return null; }
		if (!bounds || !this._isFiniteNumber(bounds.x) || !this._isFiniteNumber(bounds.y) ||
			!this._isFiniteNumber(bounds.width) || !this._isFiniteNumber(bounds.height)) { return null; }
		var matrix;
		try { matrix = guide.getConcatenatedMatrix(); } catch (err) { return null; }
		if (!this._isFiniteMatrix(matrix) || !this._isInvertible(matrix)) { return null; }
		return this._canvasBounds(bounds, matrix);
	};

	/**
	 * Computes the axis-aligned canvas bounding box of a local bounds rectangle using the full
	 * concatenated matrix (including rotation, skew, registration and negative scale).
	 *
	 * @method _canvasBounds
	 * @param {Rectangle} bounds
	 * @param {Matrix2D} matrix
	 * @return {Object|null}
	 * @protected
	 **/
	p._canvasBounds = function(bounds, matrix) {
		var points = [
			[bounds.x, bounds.y],
			[bounds.x + bounds.width, bounds.y],
			[bounds.x, bounds.y + bounds.height],
			[bounds.x + bounds.width, bounds.y + bounds.height]
		];
		var minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
		for (var i=0; i<points.length; i++) {
			var x = matrix.a*points[i][0] + matrix.c*points[i][1] + matrix.tx;
			var y = matrix.b*points[i][0] + matrix.d*points[i][1] + matrix.ty;
			if (!this._isFiniteNumber(x) || !this._isFiniteNumber(y)) { return null; }
			minX = Math.min(minX, x); minY = Math.min(minY, y);
			maxX = Math.max(maxX, x); maxY = Math.max(maxY, y);
		}
		return {x: minX, y: minY, width: maxX - minX, height: maxY - minY};
	};

	/**
	 * @method _isFiniteNumber
	 * @param {*} value
	 * @return {Boolean}
	 * @protected
	 **/
	p._isFiniteNumber = function(value) {
		return typeof value === "number" && isFinite(value);
	};

	/**
	 * @method _isFiniteMatrix
	 * @param {Matrix2D} matrix
	 * @return {Boolean}
	 * @protected
	 **/
	p._isFiniteMatrix = function(matrix) {
		return !!matrix && this._isFiniteNumber(matrix.a) && this._isFiniteNumber(matrix.b) &&
			this._isFiniteNumber(matrix.c) && this._isFiniteNumber(matrix.d) &&
			this._isFiniteNumber(matrix.tx) && this._isFiniteNumber(matrix.ty);
	};

	/**
	 * @method _isInvertible
	 * @param {Matrix2D} matrix
	 * @return {Boolean}
	 * @protected
	 **/
	p._isInvertible = function(matrix) {
		var det = matrix.a*matrix.d - matrix.b*matrix.c;
		return this._isFiniteNumber(det) && det !== 0;
	};

	/**
	 * @method _isOnStage
	 * @param {DisplayObject} obj
	 * @param {Stage} stage
	 * @return {Boolean}
	 * @protected
	 **/
	p._isOnStage = function(obj, stage) {
		var o = obj;
		while (o) {
			if (o === stage) { return true; }
			o = o.parent;
		}
		return false;
	};

	/**
	 * Visibility and alpha are evaluated along the full ancestor chain. `isVisible` is not used
	 * because zero scale is still a valid guide box for snapping, only hidden/invisible layers
	 * should be excluded.
	 * @method _isGuideVisible
	 * @param {DisplayObject} guide
	 * @return {Boolean}
	 * @protected
	 **/
	p._isGuideVisible = function(guide) {
		var o = guide;
		while (o) {
			if (!o.visible || !(o.alpha > 0)) { return false; }
			o = o.parent;
		}
		return true;
	};

	/**
	 * @method _isAncestorOrSelf
	 * @param {DisplayObject} ancestor
	 * @param {DisplayObject} descendant
	 * @return {Boolean}
	 * @protected
	 **/
	p._isAncestorOrSelf = function(ancestor, descendant) {
		var o = descendant;
		while (o) {
			if (o === ancestor) { return true; }
			o = o.parent;
		}
		return false;
	};

	/**
	 * @method _attachKeyListener
	 * @protected
	 **/
	p._attachKeyListener = function() {
		var canvas = this.stage && this.stage.canvas;
		var doc = canvas && canvas.ownerDocument;
		if (doc === this._keyDocument) { return; }
		this._detachKeyListener();
		this._keyDocument = doc || null;
		if (doc && typeof doc.addEventListener === "function") {
			doc.addEventListener("keydown", this._keyHandler, false);
		}
	};

	/**
	 * @method _detachKeyListener
	 * @protected
	 **/
	p._detachKeyListener = function() {
		var doc = this._keyDocument;
		if (doc && typeof doc.removeEventListener === "function") {
			doc.removeEventListener("keydown", this._keyHandler, false);
		}
		this._keyDocument = null;
	};

	/**
	 * @method _handleKeyDown
	 * @param {Event} evt
	 * @protected
	 **/
	p._handleKeyDown = function(evt) {
		if (this._disposed || !this._active) { return; }
		if (!evt) { return; }
		if (evt.key === "Escape" || evt.key === "Esc" || evt.keyCode === 27 || evt.which === 27) {
			this.cancel();
		}
	};


	createjs.SelectionDrag = SelectionDrag;
}());
