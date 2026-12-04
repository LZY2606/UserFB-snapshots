/*
* SelectionDrag
*
* A selection dragging controller for the EaselJS edit canvas. It listens to the
* bubbling mousedown / pressmove / pressup events of a real Stage, moves the
* deduplicated selection roots as one canvas-space displacement (converted into
* each root's parent space), and snaps the selection's min/center/max features to
* the min/center/max features of configured guide boxes with capture/release
* hysteresis. A whole drag is recorded as a single undo entry.
*
* The module follows the same no-build source conventions as the rest of the
* library and can be loaded either through the task_support VM loader or via a
* classic <script> tag in a browser example.
*/

// namespace:
this.createjs = this.createjs || {};

(function() {
	"use strict";

	// Feature ranks define the deterministic tie-break order: min, center, max.
	var FEATURES = ["min", "center", "max"];

	function isFiniteNumber(n) {
		return typeof n === "number" && isFinite(n);
	}

	/**
	 * True when `ancestor` is the node itself or one of its ancestors via the
	 * display list parent chain. Walks the chain directly so it also works for
	 * plain DisplayObject instances (which do not expose Container#contains).
	 */
	function isSelfOrAncestor(ancestor, node) {
		while (node) {
			if (node === ancestor) { return true; }
			node = node.parent;
		}
		return false;
	}

	/**
	 * Removes duplicate object references while preserving first-seen order.
	 */
	function dedupeReferences(list) {
		var out = [];
		if (!list) { return out; }
		for (var i = 0, l = list.length; i < l; i++) {
			var item = list[i];
			if (item == null) { continue; }
			var duplicate = false;
			for (var j = 0; j < out.length; j++) {
				if (out[j] === item) { duplicate = true; break; }
			}
			if (!duplicate) { out.push(item); }
		}
		return out;
	}

	/**
	 * Selection deduplication: identical references collapse, and when an
	 * ancestor and a descendant are both selected only the ancestor is kept.
	 * The relative order of the surviving roots follows first appearance.
	 */
	function dedupeSelection(list) {
		var refs = dedupeReferences(list);
		return refs.filter(function(item) {
			for (var i = 0; i < refs.length; i++) {
				var other = refs[i];
				if (other !== item && isSelfOrAncestor(other, item)) { return false; }
			}
			return true;
		});
	}

	/**
	 * Builds the axis feature map ({min, center, max}) for a canvas AABB.
	 */
	function featureMap(min, max) {
		return {
			min: min,
			center: (min + max) / 2,
			max: max
		};
	}

	/**
	 * Computes the axis-aligned bounding box of an object in canvas (stage)
	 * coordinates from its existing local bounds and its complete ancestor
	 * transform chain. Supports rotation, skew, regX/regY, negative scales and
	 * transformMatrix because it goes through getBounds + getConcatenatedMatrix.
	 *
	 * Throws RangeError when bounds are missing, values are non-finite or the
	 * concatenated transform is not invertible.
	 */
	function getCanvasBox(obj, Matrix2D) {
		var bounds = null;
		try {
			bounds = obj.getBounds ? obj.getBounds() : null;
		} catch (e) {
			bounds = null;
		}
		if (!bounds ||
			!isFiniteNumber(bounds.x) || !isFiniteNumber(bounds.y) ||
			!isFiniteNumber(bounds.width) || !isFiniteNumber(bounds.height)) {
			throw new RangeError("SelectionDrag: object has no usable bounds");
		}

		var mtx = obj.getConcatenatedMatrix(new Matrix2D());
		if (!isFiniteNumber(mtx.a) || !isFiniteNumber(mtx.b) ||
			!isFiniteNumber(mtx.c) || !isFiniteNumber(mtx.d) ||
			!isFiniteNumber(mtx.tx) || !isFiniteNumber(mtx.ty)) {
			throw new RangeError("SelectionDrag: object transform is not finite");
		}
		var determinant = mtx.a * mtx.d - mtx.b * mtx.c;
		if (!isFiniteNumber(determinant) || determinant === 0) {
			throw new RangeError("SelectionDrag: object transform is not invertible");
		}

		var x0 = bounds.x;
		var y0 = bounds.y;
		var x1 = bounds.x + bounds.width;
		var y1 = bounds.y + bounds.height;
		var corners = [[x0, y0], [x1, y0], [x0, y1], [x1, y1]];
		var minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
		for (var i = 0; i < corners.length; i++) {
			var p = mtx.transformPoint(corners[i][0], corners[i][1], {});
			if (!isFiniteNumber(p.x) || !isFiniteNumber(p.y)) {
				throw new RangeError("SelectionDrag: transformed bounds are not finite");
			}
			if (p.x < minX) { minX = p.x; }
			if (p.x > maxX) { maxX = p.x; }
			if (p.y < minY) { minY = p.y; }
			if (p.y > maxY) { maxY = p.y; }
		}
		return {minX: minX, minY: minY, maxX: maxX, maxY: maxY};
	}

	/**
	 * Visibility is judged along the whole ancestor chain: a guide hidden on any
	 * ancestor (or itself) is excluded.
	 */
	function chainIsVisible(obj) {
		var node = obj;
		while (node) {
			if (node.visible === false) { return false; }
			node = node.parent;
		}
		return true;
	}


// constructor:
	/**
	 * Creates a SelectionDrag controller bound to a real EaselJS Stage.
	 * @class SelectionDrag
	 * @param {createjs.Stage} stage The stage whose bubbling mouse events are used.
	 * @param {Object} [options]
	 * @param {Number} [options.capture=4] Snap capture threshold in canvas pixels (inclusive).
	 * @param {Number} [options.release=9] Snap release threshold in canvas pixels (strict).
	 * @constructor
	 **/
	function SelectionDrag(stage, options) {
		if (!(this instanceof SelectionDrag)) {
			return new SelectionDrag(stage, options);
		}

		if (!stage || typeof stage.addEventListener !== "function") {
			throw new TypeError("SelectionDrag: a createjs.Stage instance is required");
		}

		options = options || {};
		var capture = options.capture == null ? 4 : options.capture;
		var release = options.release == null ? 9 : options.release;
		if (!isFiniteNumber(capture) || !isFiniteNumber(release) ||
			capture < 0 || capture >= release) {
			throw new RangeError("SelectionDrag: thresholds must satisfy 0 <= capture < release");
		}

		// public configuration (configured before a press):
		this.stage = stage;
		this.capture = capture;
		this.release = release;

		// Deduplicated configuration. _selection holds the move roots (ancestor
		// winning over descendants); _guides holds eligible guide objects in
		// setGuides order (invalid/filtered guides are resolved at press time).
		this._selection = [];
		this._guides = [];

		// One entry per committed drag; each entry restores every moved object.
		this._undoStack = [];
		this._redoStack = [];

		// Active gesture snapshot (null while idle).
		this._gesture = null;
		this._disposed = false;
		this._document = null;

		// Stable bound listeners so dispose can remove exactly what was added.
		this._onMouseDown = this._handleMouseDown.bind(this);
		this._onPressMove = this._handlePressMove.bind(this);
		this._onPressUp = this._handlePressUp.bind(this);
		this._onKeyDown = this._handleKeyDown.bind(this);

		stage.addEventListener("mousedown", this._onMouseDown);
		stage.addEventListener("pressmove", this._onPressMove);
		stage.addEventListener("pressup", this._onPressUp);

		// Escape is listened for on the canvas owner document. In the no-canvas
		// Node loader a test supplies a canvas stub with an ownerDocument.
		var doc = null;
		try {
			var canvas = stage.canvas;
			if (canvas && canvas.ownerDocument) {
				doc = canvas.ownerDocument;
			} else if (typeof document !== "undefined" && document) {
				doc = document;
			}
		} catch (e) {
			doc = null;
		}
		this._document = doc;
		if (doc && typeof doc.addEventListener === "function") {
			doc.addEventListener("keydown", this._onKeyDown);
		}
	}

	var p = SelectionDrag.prototype;


// configuration:
	/**
	 * Sets the selected objects. References are deduplicated and, when an
	 * ancestor and descendant are both present, only the ancestor is retained.
	 * Changing the configuration while a gesture is active cancels it first.
	 * @param {Array<createjs.DisplayObject>} objects
	 * @return {SelectionDrag} This instance (chainable).
	 **/
	p.setSelection = function(objects) {
		if (this._gesture) { this.cancel(); }
		this._selection = dedupeSelection(objects || []);
		return this;
	};

	/**
	 * Sets the guide objects used for edge/center snapping. References are
	 * deduplicated preserving the given order. Changing the configuration while
	 * a gesture is active cancels it first.
	 * @param {Array<createjs.DisplayObject>} objects
	 * @return {SelectionDrag} This instance (chainable).
	 **/
	p.setGuides = function(objects) {
		if (this._gesture) { this.cancel(); }
		this._guides = dedupeReferences(objects || []);
		return this;
	};


// public control:
	/**
	 * Cancels the active gesture: restores the press snapshot and records no
	 * history. No-op when no gesture is active.
	 * @return {Boolean} true if an active gesture was cancelled.
	 **/
	p.cancel = function() {
		var gesture = this._gesture;
		if (!gesture) { return false; }
		this._restoreGesture(gesture);
		this._gesture = null;
		return true;
	};

	/**
	 * Undoes one committed drag (restoring every object of that commit). An
	 * active gesture is cancelled first.
	 * @return {Boolean} true when a history entry was restored.
	 **/
	p.undo = function() {
		if (this._gesture) { this.cancel(); }
		var entry = this._undoStack.pop();
		if (!entry) { return false; }
		this._applyEntry(entry, false);
		this._redoStack.push(entry);
		return true;
	};

	/**
	 * Redoes the most recently undone drag. An active gesture is cancelled first.
	 * @return {Boolean} true when a history entry was restored.
	 **/
	p.redo = function() {
		if (this._gesture) { this.cancel(); }
		var entry = this._redoStack.pop();
		if (!entry) { return false; }
		this._applyEntry(entry, true);
		this._undoStack.push(entry);
		return true;
	};

	/**
	 * Returns the current controller state. While idle delta is {x:0,y:0} and
	 * both locks are null. Lock descriptors contain the guide object plus the
	 * guide/selection feature names ("min", "center" or "max").
	 * @return {Object}
	 **/
	p.snapshot = function() {
		var gesture = this._gesture;
		if (!gesture) {
			return {
				active: false,
				delta: {x: 0, y: 0},
				locks: {x: null, y: null},
				undoDepth: this._undoStack.length,
				redoDepth: this._redoStack.length
			};
		}
		return {
			active: true,
			delta: {x: gesture.appliedX, y: gesture.appliedY},
			locks: {
				x: this._lockView(gesture.locks.x),
				y: this._lockView(gesture.locks.y)
			},
			undoDepth: this._undoStack.length,
			redoDepth: this._redoStack.length
		};
	};

	/**
	 * Removes all event listeners owned by this controller and cancels (and
	 * restores) any active gesture without committing history. The controller
	 * no longer responds to stage or document events afterwards.
	 **/
	p.dispose = function() {
		if (this._disposed) { return; }
		if (this._gesture) {
			this._restoreGesture(this._gesture);
			this._gesture = null;
		}
		this._disposed = true;
		this.stage.removeEventListener("mousedown", this._onMouseDown);
		this.stage.removeEventListener("pressmove", this._onPressMove);
		this.stage.removeEventListener("pressup", this._onPressUp);
		if (this._document && this._onKeyDown) {
			this._document.removeEventListener("keydown", this._onKeyDown);
		}
		this._document = null;
	};


// event handlers:
	p._handleMouseDown = function(evt) {
		if (this._disposed || !evt) { return; }
		// An active gesture owns the pointer; additional presses are ignored.
		if (this._gesture) { return; }

		var target = evt.target;
		var roots = this._selection;
		if (!roots.length || !target) { return; }

		// The press target must live inside one of the deduplicated selection
		// subtrees (the root itself counts).
		var startsHere = false;
		for (var i = 0; i < roots.length; i++) {
			if (isSelfOrAncestor(roots[i], target)) {
				startsHere = true;
				break;
			}
		}
		if (!startsHere) { return; }

		// Freeze all press-time geometry and validate before installing the
		// gesture so an invalid selection leaves no half gesture behind.
		var gesture;
		try {
			gesture = this._createGesture(evt);
		} catch (err) {
			this._gesture = null;
			throw err;
		}
		this._gesture = gesture;
	};

	p._handlePressMove = function(evt) {
		var gesture = this._gesture;
		if (!gesture || this._disposed || !evt) { return; }
		// Bind the gesture to the pointer that started it; ignore other pointers.
		if (evt.pointerID !== gesture.pointerID) { return; }
		this._updatePreview(gesture, evt.stageX, evt.stageY);
	};

	p._handlePressUp = function(evt) {
		var gesture = this._gesture;
		if (!gesture || this._disposed || !evt) { return; }
		if (evt.pointerID !== gesture.pointerID) { return; }

		// Use the release position as the final preview position (in real DOM
		// flows this matches the last move coordinates).
		if (isFiniteNumber(evt.stageX) && isFiniteNumber(evt.stageY)) {
			this._updatePreview(gesture, evt.stageX, evt.stageY);
		}

		this._commitGesture(gesture);
		this._gesture = null;
	};

	p._handleKeyDown = function(evt) {
		if (this._disposed || !evt) { return; }
		var key = evt.key;
		if (key === "Escape" || key === "Esc" || evt.keyCode === 27 || evt.which === 27) {
			this.cancel();
		}
	};


// gesture construction:
	/**
	 * Freezes the press snapshot: movable units with their starting values and
	 * parent-space inverse conversion, the selection outer box features and
	 * the eligible guide boxes. Throws RangeError for invalid selection geometry.
	 */
	p._createGesture = function(evt) {
		var Matrix2D = createjs.Matrix2D;
		var pressX = evt.stageX;
		var pressY = evt.stageY;
		if (!isFiniteNumber(pressX) || !isFiniteNumber(pressY)) {
			throw new RangeError("SelectionDrag: invalid press coordinates");
		}

		var roots = this._selection;
		var units = [];
		var selMinX = Infinity, selMinY = Infinity;
		var selMaxX = -Infinity, selMaxY = -Infinity;

		for (var i = 0; i < roots.length; i++) {
			var root = roots[i];
			var box = getCanvasBox(root, Matrix2D); // throws RangeError if invalid

			if (box.minX < selMinX) { selMinX = box.minX; }
			if (box.minY < selMinY) { selMinY = box.minY; }
			if (box.maxX > selMaxX) { selMaxX = box.maxX; }
			if (box.maxY > selMaxY) { selMaxY = box.maxY; }

			// Canvas displacement is converted into this root's parent space via
			// the inverse linear part of the parent's complete concatenated
			// matrix. Parent transforms stay fixed for the whole gesture because
			// deduplication guarantees no ancestor of a root is itself a root.
			var parent = root.parent || null;
			var parentMatrix = parent ?
				parent.getConcatenatedMatrix(new Matrix2D()) :
				new Matrix2D();
			if (!isFiniteNumber(parentMatrix.a) || !isFiniteNumber(parentMatrix.b) ||
				!isFiniteNumber(parentMatrix.c) || !isFiniteNumber(parentMatrix.d)) {
				throw new RangeError("SelectionDrag: parent transform is not finite");
			}
			var parentDet = parentMatrix.a * parentMatrix.d - parentMatrix.b * parentMatrix.c;
			if (!isFiniteNumber(parentDet) || parentDet === 0) {
				throw new RangeError("SelectionDrag: parent transform is not invertible");
			}

			var matrixMode = !!root.transformMatrix;
			units.push({
				obj: root,
				matrixMode: matrixMode,
				// Property-transformed objects only ever get x/y assigned.
				x0: root.x,
				y0: root.y,
				// transformMatrix objects only ever get tx/ty assigned on the
				// original matrix instance (no decomposition, no replacement).
				tx0: matrixMode ? root.transformMatrix.tx : 0,
				ty0: matrixMode ? root.transformMatrix.ty : 0,
				// Inverse linear coefficients:
				// localDx = ( d*canvasDx - c*canvasDy) / det
				// localDy = (-b*canvasDx + a*canvasDy) / det
				invA: parentMatrix.d / parentDet,
				invB: -parentMatrix.b / parentDet,
				invC: -parentMatrix.c / parentDet,
				invD: parentMatrix.a / parentDet
			});
		}

		// Guides: keep setGuides order, drop every ineligible or invalid one.
		var guideEntries = [];
		var configuredGuides = this._guides;
		for (var gi = 0; gi < configuredGuides.length; gi++) {
			var guide = configuredGuides[gi];
			if (!guide || typeof guide !== "object") { continue; }

			// Detached from the Stage.
			if (!this.stage.contains || !this.stage.contains(guide)) { continue; }

			// Hidden on the guide or any ancestor.
			if (!chainIsVisible(guide)) { continue; }

			// alpha <= 0 on the guide itself.
			if (isFiniteNumber(guide.alpha) && guide.alpha <= 0) { continue; }

			// Any ancestor/descendant (including identity) relationship with the
			// selection means the guide moves with part of the selection.
			var related = false;
			for (var ri = 0; ri < roots.length; ri++) {
				if (isSelfOrAncestor(roots[ri], guide) || isSelfOrAncestor(guide, roots[ri])) {
					related = true;
					break;
				}
			}
			if (related) { continue; }

			// Invalid guide geometry is skipped rather than aborting the drag.
			var guideBox;
			try {
				guideBox = getCanvasBox(guide, Matrix2D);
			} catch (guideErr) {
				continue;
			}

			guideEntries.push({
				obj: guide,
				order: gi,
				box: {
					x: featureMap(guideBox.minX, guideBox.maxX),
					y: featureMap(guideBox.minY, guideBox.maxY)
				}
			});
		}

		return {
			pointerID: evt.pointerID,
			pressX: pressX,
			pressY: pressY,
			units: units,
			sel: {
				x: featureMap(selMinX, selMaxX),
				y: featureMap(selMinY, selMaxY)
			},
			guides: guideEntries,
			appliedX: 0,
			appliedY: 0,
			locks: {x: null, y: null}
		};
	};


// per-move solving and applying:
	/**
	 * Recomputes the whole preview from the press snapshot: the raw canvas
	 * displacement is always current pointer minus press pointer, then the two
	 * axes are solved independently and the snapped displacement is applied to
	 * every move unit through its own parent space.
	 */
	p._updatePreview = function(gesture, stageX, stageY) {
		var rawX = stageX - gesture.pressX;
		var rawY = stageY - gesture.pressY;

		var solvedX = this._solveAxis(gesture, "x", rawX, gesture.locks.x);
		var solvedY = this._solveAxis(gesture, "y", rawY, gesture.locks.y);

		gesture.locks.x = solvedX.lock;
		gesture.locks.y = solvedY.lock;
		gesture.appliedX = solvedX.delta;
		gesture.appliedY = solvedY.delta;

		this._applyCanvasDelta(gesture, solvedX.delta, solvedY.delta);
	};

	/**
	 * Solves one axis. A held lock keeps its exact feature pair until the
	 * un-snapped selection feature is strictly farther than release from the
	 * original guide feature; only then is a fresh capture search run for this
	 * move (which may lock another guide). Without a held lock the best pair is
	 * the smallest absolute correction within capture, ties resolved by
	 * (guide order, guide feature rank, selection feature rank).
	 */
	p._solveAxis = function(gesture, axis, rawDelta, currentLock) {
		var selectionFeatures = gesture.sel[axis];
		var guides = gesture.guides;
		var capture = this.capture;
		var release = this.release;
		var lock = currentLock;

		if (lock) {
			var heldGuide = lock.entry;
			var heldGuideCoordinate = heldGuide.box[axis][lock.guideFeature];
			var rawSelectionCoordinate = selectionFeatures[lock.selectionFeature] + rawDelta;
			var heldDistance = Math.abs(rawSelectionCoordinate - heldGuideCoordinate);

			if (!(heldDistance > release)) {
				// Keep the same pair; do not switch to a closer line.
				var heldCorrection = heldGuideCoordinate - rawSelectionCoordinate;
				return {delta: rawDelta + heldCorrection, lock: lock};
			}
			// Strictly beyond release: drop the lock and search anew this move.
			lock = null;
		}

		var best = null;
		for (var gi = 0; gi < guides.length; gi++) {
			var guideEntry = guides[gi];
			var guideFeatures = guideEntry.box[axis];
			for (var gf = 0; gf < FEATURES.length; gf++) {
				var guideFeatureName = FEATURES[gf];
				var guideCoordinate = guideFeatures[guideFeatureName];
				for (var sf = 0; sf < FEATURES.length; sf++) {
					var selectionFeatureName = FEATURES[sf];
					var selectionCoordinate = selectionFeatures[selectionFeatureName] + rawDelta;
					var correction = guideCoordinate - selectionCoordinate;
					var absoluteCorrection = Math.abs(correction);
					if (absoluteCorrection > capture) { continue; }

					// Lexicographic tie key: guide order, guide feature, selection feature.
					var tieKey = guideEntry.order * 9 + gf * 3 + sf;
					if (!best ||
						absoluteCorrection < best.absoluteCorrection ||
						(absoluteCorrection === best.absoluteCorrection && tieKey < best.tieKey)) {
						best = {
							absoluteCorrection: absoluteCorrection,
							tieKey: tieKey,
							correction: correction,
							entry: guideEntry,
							guideFeature: guideFeatureName,
							selectionFeature: selectionFeatureName
						};
					}
				}
			}
		}

		if (best) {
			return {
				delta: rawDelta + best.correction,
				lock: {
					entry: best.entry,
					guide: best.entry.obj,
					guideFeature: best.guideFeature,
					selectionFeature: best.selectionFeature
				}
			};
		}
		return {delta: rawDelta, lock: null};
	};

	/**
	 * Applies one combined snapped canvas displacement to every deduplicated
	 * selection root. Each root receives the displacement converted into its
	 * own parent coordinate space and is positioned absolutely from its press
	 * snapshot value (never incrementally), so every move is a fresh
	 * computation from the same press snapshot.
	 */
	p._applyCanvasDelta = function(gesture, deltaX, deltaY) {
		var units = gesture.units;
		for (var i = 0; i < units.length; i++) {
			var unit = units[i];
			var localX = unit.invA * deltaX + unit.invC * deltaY;
			var localY = unit.invB * deltaX + unit.invD * deltaY;
			if (unit.matrixMode) {
				var matrix = unit.obj.transformMatrix;
				matrix.tx = unit.tx0 + localX;
				matrix.ty = unit.ty0 + localY;
			} else {
				unit.obj.x = unit.x0 + localX;
				unit.obj.y = unit.y0 + localY;
			}
		}
	};


// commit / restore / history:
	/**
	 * Builds one history entry for the whole drag and pushes it only when at
	 * least one object actually changed. A new commit clears the redo stack.
	 */
	p._commitGesture = function(gesture) {
		var changes = [];
		var moved = false;
		var units = gesture.units;
		for (var i = 0; i < units.length; i++) {
			var unit = units[i];
			if (unit.matrixMode) {
				var matrix = unit.obj.transformMatrix;
				changes.push({
					mode: "matrix",
					obj: unit.obj,
					fromTx: unit.tx0,
					fromTy: unit.ty0,
					toTx: matrix.tx,
					toTy: matrix.ty
				});
				if (matrix.tx !== unit.tx0 || matrix.ty !== unit.ty0) { moved = true; }
			} else {
				var obj = unit.obj;
				changes.push({
					mode: "props",
					obj: obj,
					fromX: unit.x0,
					fromY: unit.y0,
					toX: obj.x,
					toY: obj.y
				});
				if (obj.x !== unit.x0 || obj.y !== unit.y0) { moved = true; }
			}
		}
		if (moved) {
			this._undoStack.push({changes: changes});
			this._redoStack.length = 0;
		}
	};

	/**
	 * Restores every unit to its press-snapshot starting representation.
	 */
	p._restoreGesture = function(gesture) {
		var units = gesture.units;
		for (var i = 0; i < units.length; i++) {
			var unit = units[i];
			if (unit.matrixMode) {
				var matrix = unit.obj.transformMatrix;
				matrix.tx = unit.tx0;
				matrix.ty = unit.ty0;
			} else {
				unit.obj.x = unit.x0;
				unit.obj.y = unit.y0;
			}
		}
	};

	/**
	 * Applies a committed entry in the given direction: `forward` restores the
	 * committed end values (redo), otherwise the pre-drag snapshot values (undo).
	 */
	p._applyEntry = function(entry, forward) {
		var changes = entry.changes;
		for (var i = 0; i < changes.length; i++) {
			var change = changes[i];
			if (change.mode === "matrix") {
				var matrix = change.obj.transformMatrix;
				matrix.tx = forward ? change.toTx : change.fromTx;
				matrix.ty = forward ? change.toTy : change.fromTy;
			} else {
				change.obj.x = forward ? change.toX : change.fromX;
				change.obj.y = forward ? change.toY : change.fromY;
			}
		}
	};

	/**
	 * Public snapshot lock view: plain descriptor without internal bookkeeping.
	 */
	p._lockView = function(lock) {
		if (!lock) { return null; }
		return {
			guide: lock.guide,
			guideFeature: lock.guideFeature,
			selectionFeature: lock.selectionFeature
		};
	};


	createjs.SelectionDrag = SelectionDrag;
}());
