// Touch-intent checks: intent classification, same-moment threshold, inertia
// suppression stroke, long-press selection, selected-group drag and
// cancel/interrupt recovery. Runs against the real DOM with a controllable
// clock (timers, rAF and Date.now are replaced for the duration).

export default async function ({ Sortable, assert, check }) {
	// ---- controllable clock ----
	const realDateNow = Date.now;
	const realSetTimeout = window.setTimeout;
	const realClearTimeout = window.clearTimeout;
	const realSetInterval = window.setInterval;
	const realClearInterval = window.clearInterval;
	const realRaf = window.requestAnimationFrame;
	const realCaf = window.cancelAnimationFrame;

	let now = 100000;
	let timerSeq = 0;
	const timers = new Map();
	let rafSeq = 0;
	const rafs = new Map();

	Date.now = () => now;
	window.setTimeout = (fn, ms = 0) => {
		const id = ++timerSeq;
		timers.set(id, { time: now + Math.max(ms, 0), fn, interval: 0 });
		return id;
	};
	window.clearTimeout = id => { timers.delete(id); };
	window.setInterval = (fn, ms = 1) => {
		const id = ++timerSeq;
		timers.set(id, { time: now + Math.max(ms, 1), fn, interval: Math.max(ms, 1) });
		return id;
	};
	window.clearInterval = id => { timers.delete(id); };
	window.requestAnimationFrame = fn => {
		const id = 1e9 + (++rafSeq);
		rafs.set(id, fn);
		return id;
	};
	window.cancelAnimationFrame = id => { rafs.delete(id); };

	// Fires every timer/interval callback due within the next `ms`
	function advance(ms) {
		const end = now + ms;
		for (;;) {
			let dueId = -1, dueTime = Infinity;
			for (const [id, t] of timers) {
				if (t.time <= end && t.time < dueTime) { dueTime = t.time; dueId = id; }
			}
			if (dueId < 0) break;
			const t = timers.get(dueId);
			now = Math.max(now, t.time);
			if (t.interval) t.time = now + t.interval;
			else timers.delete(dueId);
			t.fn();
		}
		now = end;
	}

	// Moves the clock without firing timers (for same-moment event ordering)
	function tick(ms) { now += ms; }

	// Runs queued animation frames, `dt` ms apart
	function frames(count, dt = 16) {
		for (let i = 0; i < count; i++) {
			now += dt;
			const due = [...rafs.values()];
			rafs.clear();
			for (const fn of due) fn();
			advance(0);
		}
	}

	// ---- DOM helpers ----
	function makeList(n = 30) {
		const list = document.createElement('ul');
		for (let i = 0; i < n; i++) {
			const li = document.createElement('li');
			li.setAttribute('data-id', String(i));
			li.textContent = 'Item ' + i;
			list.appendChild(li);
		}
		document.body.appendChild(list);
		return list;
	}

	function touch(type, target, x, y, id = 1) {
		const evt = new PointerEvent(type, {
			bubbles: true, cancelable: true, composed: true,
			pointerId: id, pointerType: 'touch', isPrimary: id === 1,
			button: 0, buttons: type === 'pointerup' ? 0 : 1,
			clientX: x, clientY: y
		});
		target.dispatchEvent(evt);
		return evt;
	}

	const center = (list, i) => {
		const r = list.children[i].getBoundingClientRect();
		return { x: r.left + 30, y: r.top + 20 };
	};
	const ids = list => [...list.children].map(c => c.getAttribute('data-id')).join(',');
	const selectedIds = list => [...list.querySelectorAll('.sortable-selected')].map(c => c.getAttribute('data-id')).join(',');

	function tap(list, i) {
		const { x, y } = center(list, i);
		touch('pointerdown', list.children[i], x, y);
		advance(50);
		touch('pointerup', list.children[i], x, y);
	}

	const baseOptions = {
		touchIntent: true,
		multiDrag: true,
		forceFallback: true,
		animation: 0
	};

	try {
		// ================= selection =================
		{
			const list = makeList();
			let selects = 0, deselects = 0;
			const sortable = new Sortable(list, {
				...baseOptions,
				onSelect: () => selects++,
				onDeselect: () => deselects++
			});

			// A press released below the threshold toggles the item exactly once
			tap(list, 1);
			check('selection', selectedIds(list) === '1' && selects === 1 && deselects === 0);
			tap(list, 1);
			check('selection', selectedIds(list) === '' && selects === 1 && deselects === 1);

			// Long-press on an unselected item selects only it and keeps the rest
			tap(list, 0);
			const c2 = center(list, 2);
			touch('pointerdown', list.children[2], c2.x, c2.y);
			advance(300);
			check('selection', selectedIds(list) === '0,2' && selects === 3);

			// Moving after the long-press selection neither scrolls nor drags
			touch('pointermove', document, c2.x, c2.y - 40);
			advance(50);
			check('selection', list.scrollTop === 0 && !document.querySelector('.sortable-fallback') && !Sortable.active);
			touch('pointerup', document, c2.x, c2.y - 40);
			check('selection', selectedIds(list) === '0,2' && selects === 3 && deselects === 1);

			// A tap released outside the list still toggles once and never clears the rest
			const c4 = center(list, 4);
			touch('pointerdown', list.children[4], c4.x, c4.y);
			advance(20);
			touch('pointerup', document.body, c4.x, 2);
			check('selection', selectedIds(list) === '0,2,4' && selects === 4 && deselects === 1);

			// A browse released outside the list keeps the selection as well
			const c5 = center(list, 5);
			touch('pointerdown', list.children[5], c5.x, c5.y);
			touch('pointermove', document, c5.x, c5.y - 30);
			advance(100); // let the finger rest so no inertia starts
			touch('pointerup', document.body, c5.x, 2);
			check('selection', selectedIds(list) === '0,2,4' && selects === 4 && deselects === 1);
			check('scroll', list.scrollTop === 30);

			sortable.destroy();
			list.remove();
		}

		// ================= scroll =================
		{
			const list = makeList();
			const sortable = new Sortable(list, { ...baseOptions });
			const maxScroll = list.scrollHeight - list.clientHeight;
			assert(maxScroll > 0, 'list must be scrollable');

			// Browse: scrollTop follows the finger's vertical delta in reverse, clamped
			const c4 = center(list, 4);
			touch('pointerdown', list.children[4], c4.x, c4.y);
			touch('pointermove', document, c4.x, c4.y - 100);
			check('scroll', list.scrollTop === 100);
			touch('pointermove', document, c4.x, c4.y - 60);
			check('scroll', list.scrollTop === 60);
			touch('pointermove', document, c4.x, c4.y - 5000);
			check('scroll', list.scrollTop === maxScroll);
			advance(100); // rest before release: no inertia
			touch('pointerup', document, c4.x, c4.y - 5000);
			frames(5);
			check('scroll', list.scrollTop === maxScroll);

			// Threshold reached exactly at the 300ms mark: movement wins over long-press
			list.scrollTop = 0;
			const c1 = center(list, 1);
			touch('pointerdown', list.children[1], c1.x, c1.y);
			advance(299);
			tick(1); // now === press + 300ms
			touch('pointermove', document, c1.x, c1.y - 8);
			advance(10);
			check('scroll', list.scrollTop === 8 && selectedIds(list) === '');
			touch('pointerup', document, c1.x, c1.y - 8);

			// 7px at the same moment stays a long-press and selects
			list.scrollTop = 0;
			touch('pointerdown', list.children[1], c1.x, c1.y);
			advance(299);
			tick(1);
			touch('pointermove', document, c1.x, c1.y - 7);
			advance(1); // the long-press timer fires at 300ms
			check('selection', selectedIds(list) === '1' && list.scrollTop === 0);
			touch('pointerup', document, c1.x, c1.y - 7);
			check('selection', selectedIds(list) === '1');

			// Inertia: release velocity from the earliest/latest samples inside 80ms
			list.scrollTop = 0;
			const c4b = center(list, 4);
			touch('pointerdown', list.children[4], c4b.x, c4b.y); // t = T
			advance(50);
			touch('pointermove', document, c4b.x, c4b.y - 20); // T+50
			advance(870);
			touch('pointermove', document, c4b.x, c4b.y - 50); // T+920
			advance(60);
			touch('pointermove', document, c4b.x, c4b.y - 100); // T+980
			advance(20); // T+1000
			touch('pointerup', document, c4b.x, c4b.y - 100);
			// Window samples: (T+920, y-50) and (T+980, y-100) -> finger v = -50/60 px/ms,
			// scroll v = +50/60 px/ms, total distance = v^2 / (2 * 0.004) ≈ 86.81
			const expected = 100 + Math.pow(50 / 60, 2) / (2 * 0.004);
			frames(1);
			check('scroll', list.scrollTop > 100 && list.scrollTop < expected);
			frames(30);
			check('scroll', Math.abs(list.scrollTop - expected) < 2 && rafs.size === 0);

			// A press during inertia stops it at the last displayed position, and
			// the whole stroke is suppressed: no selection, no drag, no new inertia
			const flick = center(list, 5);
			touch('pointerdown', list.children[5], flick.x, flick.y);
			advance(20);
			touch('pointermove', document, flick.x, flick.y - 30);
			advance(20);
			touch('pointermove', document, flick.x, flick.y - 60);
			touch('pointerup', document, flick.x, flick.y - 60);
			frames(3);
			const frozen = list.scrollTop;
			check('scroll', frozen > 0 && rafs.size === 1);
			const pr = center(list, 3);
			touch('pointerdown', list.children[3], pr.x, pr.y);
			check('scroll', list.scrollTop === frozen && rafs.size === 0);
			touch('pointermove', document, pr.x, pr.y - 30);
			advance(50);
			touch('pointerup', document, pr.x, pr.y - 30);
			frames(10);
			check('scroll', list.scrollTop === frozen && selectedIds(list) === '1');

			// The stroke after the suppressed one behaves normally again
			tap(list, 3);
			check('selection', selectedIds(list) === '1,3');

			sortable.destroy();
			list.remove();
		}

		// ================= drag =================
		{
			const list = makeList();
			let selects = 0, updates = 0, sorts = 0, ends = 0;
			const sortable = new Sortable(list, {
				...baseOptions,
				onSelect: () => selects++,
				onUpdate: () => updates++,
				onSort: () => sorts++,
				onEnd: () => ends++
			});

			tap(list, 1);
			tap(list, 3);
			check('drag', selectedIds(list) === '1,3' && selects === 2);

			// Long-press on an already selected item does not reselect
			const c1 = center(list, 1);
			touch('pointerdown', list.children[1], c1.x, c1.y);
			advance(300);
			check('drag', selects === 2 && selectedIds(list) === '1,3');

			// 5px from the hold position is not enough, 8px starts the group drag
			touch('pointermove', document, c1.x, c1.y + 5);
			advance(20);
			check('drag', !document.querySelector('.sortable-fallback'));
			touch('pointermove', document, c1.x, c1.y + 8);
			touch('pointermove', document, c1.x, c1.y + 9);
			advance(0);
			check('drag', !!document.querySelector('.sortable-fallback') && Sortable.active === sortable);

			// Drag the selected group down over item 4 and release
			touch('pointermove', document, c1.x, 100);
			advance(60);
			touch('pointermove', document, c1.x, 130);
			advance(60);
			touch('pointermove', document, c1.x, 150);
			advance(60);
			touch('pointerup', document, c1.x, 150);

			const order = sortable.toArray();
			const i1 = order.indexOf('1'), i3 = order.indexOf('3');
			check('drag', updates === 1 && sorts === 1 && ends === 1);
			check('drag', i1 > 1 && i3 === i1 + 1 && order[0] === '0' && order.length === 30);
			check('drag', selectedIds(list) === '1,3');

			sortable.destroy();
			list.remove();
		}

		// ================= interrupt =================
		{
			const list = makeList();
			let selects = 0, updates = 0, sorts = 0;
			const sortable = new Sortable(list, {
				...baseOptions,
				onSelect: () => selects++,
				onUpdate: () => updates++,
				onSort: () => sorts++
			});

			// A second contact during a pending stroke ends the session
			const c1 = center(list, 1);
			touch('pointerdown', list.children[1], c1.x, c1.y, 1);
			advance(50);
			const c2 = center(list, 2);
			touch('pointerdown', list.children[2], c2.x, c2.y, 2);
			touch('pointerup', document, c1.x, c1.y, 1);
			touch('pointerup', document, c2.x, c2.y, 2);
			check('interrupt', selects === 0 && selectedIds(list) === '' && list.scrollTop === 0);
			// The stroke after the interrupt behaves normally
			tap(list, 1);
			check('interrupt', selectedIds(list) === '1' && selects === 1);

			// A second contact during a sort preview restores the pre-stroke DOM
			// order without a sort commit, and keeps the completed selection
			tap(list, 3);
			const before = ids(list);
			touch('pointerdown', list.children[1], c1.x, c1.y, 1);
			advance(300);
			touch('pointermove', document, c1.x, c1.y + 8);
			touch('pointermove', document, c1.x, c1.y + 9);
			advance(0);
			touch('pointermove', document, c1.x, 150);
			advance(60);
			check('interrupt', ids(list) !== before && !!document.querySelector('.sortable-fallback'));
			const c7 = center(list, 7);
			touch('pointerdown', list.children[7], c7.x, c7.y, 2);
			check('interrupt', ids(list) === before);
			check('interrupt', updates === 0 && sorts === 0);
			check('interrupt', selectedIds(list) === '1,3');
			check('interrupt', !document.querySelector('.sortable-fallback') && !Sortable.active);

			// New contacts are ignored until every touch point is released
			touch('pointerup', document, c1.x, 150, 1);
			const c5 = center(list, 5);
			touch('pointerdown', list.children[5], c5.x, c5.y, 3);
			touch('pointerup', document, c5.x, c5.y, 3);
			touch('pointerup', document, c7.x, c7.y, 2);
			check('interrupt', selectedIds(list) === '1,3' && selects === 2);
			tap(list, 5);
			check('interrupt', selectedIds(list) === '1,3,5' && selects === 3);

			// pointercancel neither toggles nor starts inertia
			const c4 = center(list, 4);
			touch('pointerdown', list.children[4], c4.x, c4.y, 1);
			touch('pointermove', document, c4.x, c4.y - 40);
			check('interrupt', list.scrollTop === 40);
			touch('pointercancel', document, c4.x, c4.y - 40, 1);
			frames(10);
			check('interrupt', list.scrollTop === 40 && selectedIds(list) === '1,3,5');
			// The stroke after the cancel behaves normally
			tap(list, 4);
			check('interrupt', selectedIds(list) === '1,3,4,5' && selects === 4);

			// Window blur releases the stroke without selecting
			const c6 = center(list, 6);
			touch('pointerdown', list.children[6], c6.x, c6.y, 1);
			advance(50);
			window.dispatchEvent(new Event('blur'));
			touch('pointerup', document, c6.x, c6.y, 1);
			advance(500); // a stale long-press timer must not fire
			check('interrupt', selects === 4 && selectedIds(list) === '1,3,4,5');

			// destroy releases the stroke's timers and listeners (and MultiDrag's
			// own destroy-time cleanup clears the selection, as without touchIntent)
			const c8 = center(list, 8);
			touch('pointerdown', list.children[8], c8.x, c8.y, 1);
			advance(100);
			sortable.destroy();
			touch('pointerup', document, c8.x, c8.y, 1);
			advance(500);
			check('interrupt', selectedIds(list) === '');
			list.remove();
		}
	} finally {
		Date.now = realDateNow;
		window.setTimeout = realSetTimeout;
		window.clearTimeout = realClearTimeout;
		window.setInterval = realSetInterval;
		window.clearInterval = realClearInterval;
		window.requestAnimationFrame = realRaf;
		window.cancelAnimationFrame = realCaf;
	}
}
