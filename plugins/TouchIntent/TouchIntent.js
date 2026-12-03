import {
	closest,
	toggleClass,
	css
} from '../../src/utils.js';

import dispatchEvent from '../../src/EventDispatcher.js';

import Sortable from '../../src/Sortable.js';

// Stroke states for a single-finger touch session
const IDLE = 'idle',
	PENDING = 'pending', // pressed, intent not yet classified
	BROWSE = 'browse', // classified as scrolling
	HOLD = 'hold', // long-press selected an unselected item; no drag this stroke
	AWAIT_DRAG = 'awaitDrag', // long-press on a selected item; 8px more starts the drag
	DRAGGING = 'dragging', // handed off to Sortable's fallback drag
	SUPPRESS = 'suppress', // stroke that only stops inertia
	INTERRUPTED = 'interrupted'; // ended by a second contact, waiting for all touches up

function TouchIntentPlugin() {
	function TouchIntent(sortable) {
		// Bind all private methods
		for (let fn in this) {
			if (fn.charAt(0) === '_' && typeof this[fn] === 'function') {
				this[fn] = this[fn].bind(this);
			}
		}

		this.defaults = {
			touchIntent: false,
			touchIntentDelay: 300, // ms of holding before a press becomes a long-press
			touchIntentThreshold: 8, // CSS px of max-axis displacement that classifies a stroke
			touchIntentInertiaWindow: 80, // ms of move samples used for the release velocity
			touchIntentInertiaDeceleration: 0.004 // px/ms^2
		};

		this._state = IDLE;
		this._gen = 0; // generation counter: stale timers/frames of old strokes must no-op
		this._pointerId = null;
		this._pressTimer = null;
		this._inertiaFrame = null;
		this._activePointers = new Set();
		this._samples = [];
		this._replaying = false;

		// Capture phase: intent classification must see touch presses before
		// Sortable's own bubble-phase pointerdown handler.
		sortable.el.addEventListener('pointerdown', this._onPointerDown, true);

		if (sortable.options.touchIntent) {
			// The component takes over vertical touch scrolling itself instead
			// of competing with the browser's native inertia.
			css(sortable.el, 'touchAction', 'none');
		}
	}

	TouchIntent.prototype = {
		_enabled: function () {
			let options = this.options;
			return !!(options && options.touchIntent && options.supportPointer && !options.disabled);
		},

		_swallow: function (evt) {
			evt.cancelable && evt.preventDefault();
			evt.stopPropagation && evt.stopPropagation();
		},

		_onPointerDown: function (/** PointerEvent */evt) {
			if (this._replaying || evt.pointerType !== 'touch' || !evt.cancelable || !this._enabled()) {
				return; // touchIntent off, mouse and synthetic replays keep the original behavior
			}

			if (this._state === INTERRUPTED) {
				// Ignoring new contacts until every touch point is released
				this._activePointers.add(evt.pointerId);
				this._swallow(evt);
				return;
			}

			if (this._state !== IDLE) {
				// A second contact arrived: end the current touch session
				this._activePointers.add(evt.pointerId);
				this._swallow(evt);
				this._interrupt();
				return;
			}

			if (this._inertiaFrame !== null) {
				// Stop inertia at the last displayed position; this whole stroke
				// only stops inertia — no selection, no drag, no new inertia.
				this._stopInertia();
				this._beginStroke(evt);
				this._state = SUPPRESS;
				return;
			}

			let target = closest(evt.target, this.options.draggable, this.sortable.el, false);
			if (!target || target.animated) return;

			this._beginStroke(evt);
			this._state = PENDING;
			this._pressItem = target;
			this._wasSelected = target.classList.contains(this.options.selectedClass);

			let gen = this._gen;
			this._pressTimer = setTimeout(() => {
				if (gen !== this._gen) return; // stale long-press callback of an old stroke
				this._pressTimer = null;
				this._onLongPress();
			}, this.options.touchIntentDelay);
		},

		_beginStroke: function (evt) {
			this._gen++;
			this._pointerId = evt.pointerId;
			this._startX = evt.clientX;
			this._startY = evt.clientY;
			this._maxDist = 0;
			this._scrollStart = this.sortable.el.scrollTop;
			this._samples.length = 0;
			this._savedOrder = [].slice.call(this.sortable.el.children);
			this._activePointers = new Set([evt.pointerId]);
			this._swallow(evt);
			this._bindSession();
		},

		_bindSession: function () {
			let doc = this.sortable.el.ownerDocument,
				win = doc.defaultView || window;
			this._doc = doc;
			this._win = win;
			doc.addEventListener('pointermove', this._onPointerMove, true);
			doc.addEventListener('pointerup', this._onPointerUp, true);
			doc.addEventListener('pointercancel', this._onPointerCancel, true);
			doc.addEventListener('touchcancel', this._onTouchCancel, true);
			doc.addEventListener('pointerdown', this._onSessionPointerDown, true);
			win.addEventListener('blur', this._onWindowBlur, true);
		},

		_unbindSession: function () {
			if (!this._doc) return;
			let doc = this._doc,
				win = this._win;
			doc.removeEventListener('pointermove', this._onPointerMove, true);
			doc.removeEventListener('pointerup', this._onPointerUp, true);
			doc.removeEventListener('pointercancel', this._onPointerCancel, true);
			doc.removeEventListener('touchcancel', this._onTouchCancel, true);
			doc.removeEventListener('pointerdown', this._onSessionPointerDown, true);
			win.removeEventListener('blur', this._onWindowBlur, true);
			this._doc = this._win = null;
		},

		_onSessionPointerDown: function (/** PointerEvent */evt) {
			if (this._replaying) return;
			if (this._state === INTERRUPTED) {
				this._activePointers.add(evt.pointerId);
				this._swallow(evt);
				return;
			}
			if (this._state === IDLE || evt.pointerId === this._pointerId) return;
			// A second contact anywhere ends the current touch session
			this._activePointers.add(evt.pointerId);
			this._swallow(evt);
			this._interrupt();
		},

		_onPointerMove: function (/** PointerEvent */evt) {
			if (evt.pointerId !== this._pointerId) return;
			let state = this._state;
			if (state !== PENDING && state !== BROWSE && state !== AWAIT_DRAG) return;

			let options = this.options,
				threshold = options.touchIntentThreshold,
				dx = evt.clientX - this._startX,
				dy = evt.clientY - this._startY;

			// Displacement is the maximum axis distance from the press point
			this._maxDist = Math.max(this._maxDist, Math.abs(dx), Math.abs(dy));
			this._samples.push({ t: Date.now(), x: evt.clientX, y: evt.clientY });

			if (state === PENDING && this._maxDist >= threshold) {
				// Classified as browsing: never re-enters long-press for this stroke
				this._clearPressTimer();
				this._state = state = BROWSE;
			}

			if (state === BROWSE) {
				// scrollTop follows the finger's vertical delta in reverse
				this._scrollTo(this._scrollStart - dy);
			} else if (state === AWAIT_DRAG) {
				let hx = evt.clientX - this._holdX,
					hy = evt.clientY - this._holdY;
				if (Math.max(Math.abs(hx), Math.abs(hy)) >= threshold) {
					this._startDrag(evt);
				}
			}
		},

		_onLongPress: function () {
			if (this._state !== PENDING) return;

			if (this._maxDist >= this.options.touchIntentThreshold) {
				// Movement wins when the threshold is reached at the same moment
				this._state = BROWSE;
				return;
			}

			let last = this._samples[this._samples.length - 1];
			this._holdX = last ? last.x : this._startX;
			this._holdY = last ? last.y : this._startY;

			if (this._wasSelected) {
				// Already selected: moving past the threshold from the hold
				// position starts the existing MultiDrag group sort
				this._state = AWAIT_DRAG;
			} else {
				// Select only the pressed item, keep the rest of the selection;
				// this stroke can no longer start a drag
				this._setSelected(this._pressItem, true, null);
				this._state = HOLD;
			}
		},

		_onPointerUp: function (/** PointerEvent */evt) {
			let state = this._state;
			if (state === IDLE) return;
			this._activePointers.delete(evt.pointerId);

			if (state === INTERRUPTED) {
				this._swallow(evt);
				if (!this._activePointers.size) this._endSession();
				return;
			}

			if (evt.pointerId !== this._pointerId) return;

			if (state !== DRAGGING) {
				// Keep this release away from MultiDrag's implicit deselect and
				// other document handlers — releasing outside the list must not
				// clear the selection.
				this._swallow(evt);
			}

			if (state === PENDING) {
				// Released before the threshold: toggle the pressed item once
				this._toggleSelected(this._pressItem, evt);
				this._endSession();
			} else if (state === BROWSE) {
				this._endSession();
				this._startInertia();
			} else {
				// HOLD / AWAIT_DRAG / SUPPRESS: nothing further happens on release.
				// DRAGGING: Sortable's own drop handling commits the sort.
				this._endSession();
			}
		},

		_onPointerCancel: function (/** PointerEvent */evt) {
			if (this._state === IDLE) return;
			this._activePointers.delete(evt.pointerId);
			this._swallow(evt);
			if (this._state === INTERRUPTED) {
				if (!this._activePointers.size) this._endSession();
				return;
			}
			// Cancel never toggles selection and never starts inertia
			this._cancelStroke();
			this._endSession();
		},

		_onTouchCancel: function (evt) {
			if (this._state === IDLE) return;
			this._swallow(evt);
			this._cancelStroke();
			this._endSession();
		},

		_onWindowBlur: function () {
			if (this._state === IDLE) return;
			this._cancelStroke();
			this._endSession();
		},

		_interrupt: function () {
			// Keep completed selections, restore any sort preview without
			// committing it, stop auto-scroll, then wait for all contacts to lift
			this._cancelStroke();
			this._state = INTERRUPTED;
			if (!this._activePointers.size) this._endSession();
		},

		_cancelStroke: function () {
			this._clearPressTimer();
			this._stopInertia();
			if (this._state === DRAGGING) this._revertDrag();
		},

		_revertDrag: function () {
			let sortable = this.sortable,
				options = sortable.options,
				dragged = Sortable.dragged,
				ghost = Sortable.ghost;

			// End Sortable's drag quietly (no commit events) and release the
			// listeners, timers and auto-scroll held by this stroke
			sortable._onDrop();

			if (ghost && ghost.parentNode) ghost.parentNode.removeChild(ghost);

			if (dragged) {
				toggleClass(dragged, options.chosenClass, false);
				toggleClass(dragged, options.ghostClass, false);
				toggleClass(dragged, options.dragClass, false);
				dragged.style['will-change'] = '';
			}

			// Restore the DOM order from before this stroke, without a sort commit
			let el = sortable.el;
			this._savedOrder.forEach(child => el.appendChild(child));
		},

		_startDrag: function (evt) {
			let item = this._pressItem;
			if (!item) return;
			this._clearPressTimer();
			this._state = DRAGGING;

			// Hand the stroke over to Sortable's existing fallback drag (and
			// MultiDrag) by replaying the press at the current position
			this._replaying = true;
			try {
				item.dispatchEvent(new PointerEvent('pointerdown', {
					bubbles: true,
					cancelable: true,
					composed: true,
					pointerId: this._pointerId,
					pointerType: 'touch',
					isPrimary: true,
					button: 0,
					buttons: 1,
					clientX: evt.clientX,
					clientY: evt.clientY
				}));
			} finally {
				this._replaying = false;
			}
		},

		_toggleSelected: function (item, originalEvent) {
			if (!item) return;
			this._setSelected(item, !item.classList.contains(this.options.selectedClass), originalEvent);
		},

		_setSelected: function (item, selected, originalEvent) {
			if (!item || !this.options.multiDrag || !Sortable.utils.select) return;
			let sortable = this.sortable,
				isSelected = item.classList.contains(this.options.selectedClass);
			if (selected === isSelected) return;

			if (selected) {
				Sortable.utils.select(item);
			} else {
				Sortable.utils.deselect(item);
			}

			dispatchEvent({
				sortable,
				rootEl: sortable.el,
				name: selected ? 'select' : 'deselect',
				targetEl: item,
				originalEvent
			});
		},

		_scrollTo: function (value) {
			let el = this.sortable.el,
				max = Math.max(el.scrollHeight - el.clientHeight, 0);
			el.scrollTop = Math.min(Math.max(value, 0), max);
		},

		_startInertia: function () {
			let options = this.options,
				windowMs = options.touchIntentInertiaWindow,
				now = Date.now(),
				samples = [];

			for (let i = 0; i < this._samples.length; i++) {
				if (now - this._samples[i].t <= windowMs) samples.push(this._samples[i]);
			}

			// Need an earliest and a latest sample at different times, with the
			// latest one still inside the window before the release
			if (samples.length < 2) return;
			let first = samples[0],
				last = samples[samples.length - 1];
			if (last.t <= first.t) return;

			// scrollTop velocity has the opposite sign of the finger velocity
			let velocity = -(last.y - first.y) / (last.t - first.t);
			if (!velocity) return;

			let el = this.sortable.el,
				decel = options.touchIntentInertiaDeceleration,
				gen = this._gen,
				lastT = now,
				raf = (window.requestAnimationFrame || function (fn) { return setTimeout(fn, 16); }).bind(window);

			const step = () => {
				this._inertiaFrame = null;
				if (gen !== this._gen) return; // stale frame of an old stroke

				let t = Date.now(),
					dt = t - lastT;
				lastT = t;

				if (dt > 0) {
					let sign = velocity > 0 ? 1 : -1,
						speed = Math.abs(velocity),
						stopTime = speed / decel,
						disp,
						done = false;

					if (stopTime <= dt) {
						// Comes to rest within this frame
						disp = sign * speed * stopTime / 2;
						done = true;
					} else {
						// Displacement over the actually elapsed time
						disp = sign * (speed * dt - 0.5 * decel * dt * dt);
						velocity = sign * (speed - decel * dt);
					}

					let max = Math.max(el.scrollHeight - el.clientHeight, 0),
						prev = el.scrollTop,
						next = Math.min(Math.max(prev + disp, 0), max);
					el.scrollTop = next;

					if (done || Math.abs(next - (prev + disp)) > 1) {
						// Decelerated to zero or hit an edge
						return;
					}
				}
				this._inertiaFrame = raf(step);
			};

			this._inertiaFrame = raf(step);
		},

		_stopInertia: function () {
			if (this._inertiaFrame !== null) {
				let caf = window.cancelAnimationFrame || clearTimeout;
				caf.call(window, this._inertiaFrame);
				this._inertiaFrame = null;
			}
			this._gen++; // invalidate stale frames
		},

		_clearPressTimer: function () {
			if (this._pressTimer !== null) {
				clearTimeout(this._pressTimer);
				this._pressTimer = null;
			}
		},

		_endSession: function () {
			this._gen++;
			this._clearPressTimer();
			this._unbindSession();
			this._state = IDLE;
			this._pointerId = null;
			this._pressItem = null;
			this._activePointers.clear();
		},

		destroyGlobal: function () {
			if (this._state !== IDLE) {
				this._cancelStroke();
				this._endSession();
			}
			this._stopInertia();
			let el = this.sortable.el;
			if (el) {
				el.removeEventListener('pointerdown', this._onPointerDown, true);
				if (this.options.touchIntent) css(el, 'touchAction', '');
			}
		}
	};

	return Object.assign(TouchIntent, {
		// Static properties
		pluginName: 'touchIntent',
		initializeByDefault: true
	});
}

export default TouchIntentPlugin;
