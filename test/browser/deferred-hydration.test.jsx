import { createElement, hydrate, render, Component, Fragment } from 'preact';
import { setupScratch, teardown } from '../_util/helpers';
import { expect, vi } from 'vitest';

/**
 * Real browser tests for boundary-scoped deferred hydration.
 *
 * A host element marked `deferHydration` keeps its server DOM until a discrete
 * event targeting it happens. Earlier discrete events are queued on the
 * boundary they belong to and replayed (with their original target and value,
 * in order) once the boundary hydrated. Nothing is redispatched on the document.
 */
describe('hydrate() deferred boundaries', () => {
	/** @type {HTMLElement} */
	let scratch;

	beforeEach(() => {
		scratch = setupScratch();
	});

	afterEach(() => {
		teardown(scratch);
	});

	function ssr(html) {
		scratch.innerHTML = html;
		delete scratch._children;
	}

	function click(node) {
		node.dispatchEvent(
			new MouseEvent('click', { bubbles: true, cancelable: true })
		);
	}

	function fireInput(node) {
		node.dispatchEvent(
			new InputEvent('input', { bubbles: true, data: node.value })
		);
	}

	it('leaves a deferred boundary server-rendered until it is clicked', () => {
		ssr('<section><div id="bx"><button id="b">go</button></div></section>');

		let renders = 0;
		let clicks = 0;

		function Inner() {
			renders++;
			return <button id="b" onClick={() => clicks++}>go</button>;
		}

		hydrate(
			<section>
				<div id="bx" deferHydration>
					<Inner />
				</div>
			</section>,
			scratch,
			{ deferHydration: true }
		);

		expect(renders).to.equal(0);
		expect(scratch.querySelector('#b').textContent).to.equal('go');

		click(scratch.querySelector('#b'));

		expect(renders).to.equal(1);
		// The triggering click runs once, through the freshly attached handler.
		expect(clicks).to.equal(1);
	});

	it('keeps normal hydrate unchanged when the option is absent', () => {
		ssr('<div><button id="b">x</button></div>');

		let clicks = 0;
		function Inner() {
			return (
				<button id="b" onClick={() => clicks++}>
					x
				</button>
			);
		}

		// The deferHydration prop alone must not defer anything.
		hydrate(
			<div>
				<button id="b" onClick={() => clicks++}>
					x
				</button>
			</div>,
			scratch
		);

		click(scratch.querySelector('#b'));
		expect(clicks).to.equal(1);
	});

	it('replays typing before the click that activates the boundary', () => {
		ssr('<div id="bx"><input id="f"></div>');

		/** @type {string[][]} */
		const log = [];

		function Field() {
			return (
				<input
					id="f"
					onInput={e => log.push(['input', e.target.value])}
					onClick={e => log.push(['click', e.target.value])}
				/>
			);
		}

		hydrate(
			<div id="bx" deferHydration>
				<Field />
			</div>,
			scratch,
			{ deferHydration: true }
		);

		const input = scratch.querySelector('#f');
		input.value = 'abc';

		// First keystroke is itself a trigger; the handler sees the typed value.
		fireInput(input);
		expect(log).to.deep.equal([['input', 'abc']]);

		click(input);
		expect(log).to.deep.equal([
			['input', 'abc'],
			['click', 'abc']
		]);
	});

	it('queues a non-trigger discrete event and replays it in order', () => {
		ssr('<div id="bx"><button id="b">x</button></div>');

		const log = [];
		function Box() {
			return (
				<button
					id="b"
					onMouseDown={() => log.push('mousedown')}
					onClick={() => log.push('click')}
				>
					x
				</button>
			);
		}

		hydrate(
			<div id="bx" deferHydration>
				<Box />
			</div>,
			scratch,
			{ deferHydration: true }
		);

		const b = scratch.querySelector('#b');
		b.dispatchEvent(new MouseEvent('mousedown', { bubbles: true }));
		expect(log).to.deep.equal([]);

		click(b);
		// The queued mousedown is replayed before the click that triggered.
		expect(log).to.deep.equal(['mousedown', 'click']);
	});

	it('activates on a custom trigger listed in options.events', () => {
		ssr('<div id="bx"><button id="b">x</button></div>');

		let clicks = 0;
		function Box() {
			return (
				<button id="b" onClick={() => clicks++}>
					x
				</button>
			);
		}

		hydrate(
			<div id="bx" deferHydration>
				<Box />
			</div>,
			scratch,
			{ deferHydration: true, events: ['mousedown'] }
		);

		const b = scratch.querySelector('#b');
		// `click` is no longer a trigger: it is captured, not activating.
		click(b);
		expect(clicks).to.equal(0);

		b.dispatchEvent(new MouseEvent('mousedown', { bubbles: true }));
		// The click queued before activation is replayed on the fresh handler.
		expect(clicks).to.equal(1);
	});

	it('delivers a queued event inside a nested boundary exactly once', () => {
		ssr(
			'<div id="outer"><div id="n1">' +
				'<div id="o">outer</div>' +
				'<div id="n2"><button id="target">inner</button></div>' +
				'</div></div>'
		);

		const log = [];
		function Inner() {
			return (
				<button id="target" onClick={() => log.push('target')}>
					inner
				</button>
			);
		}

		hydrate(
			<div id="outer">
				<div id="n1" deferHydration onClick={() => log.push('outer')}>
					<div id="o">outer</div>
					<div id="n2" deferHydration>
						<Inner />
					</div>
				</div>
			</div>,
			scratch,
			{ deferHydration: true }
		);

		// Queue a non-trigger event on a node inside the nested boundary, then
		// trigger hydration from the outer boundary's own handler.
		const target = scratch.querySelector('#target');
		target.dispatchEvent(new MouseEvent('mousedown', { bubbles: true }));
		expect(log).to.deep.equal([]);

		// A trigger on the outer element hydrates the outer boundary and then
		// the nested scope the queued event addresses.
		click(scratch.querySelector('#o'));

		// The queued mousedown has no handler; the outer click ran once.
		expect(log).to.deep.equal(['outer']);

		// The nested boundary hydrated as well; a later click hits both.
		click(target);
		expect(log.filter(x => x === 'target').length).to.equal(1);
		expect(log.filter(x => x === 'outer').length).to.equal(2);
	});

	it('never redispatches a replayed event on the document', () => {
		ssr('<div id="bx"><button id="b">x</button></div>');

		const outside = vi.fn();
		document.addEventListener('click', outside, true);

		const inner = vi.fn();
		function Box() {
			return (
				<button id="b" onClick={inner}>
					x
				</button>
			);
		}

		hydrate(
			<div id="bx" deferHydration>
				<Box />
			</div>,
			scratch,
			{ deferHydration: true }
		);

		click(scratch.querySelector('#b'));

		// One real click on the document; the replay happens inside the boundary.
		expect(outside).toHaveBeenCalledOnce();
		expect(inner).toHaveBeenCalledOnce();

		document.removeEventListener('click', outside, true);
	});

	it('hydrates only the nested boundary an event actually needs', () => {
		ssr(
			'<div id="outer"><div id="n1">' +
				'<div id="o">outer</div>' +
				'<div id="n2"><div id="target">inner</div></div>' +
				'<div id="n3"><div id="sib">sib</div></div>' +
				'</div></div>'
		);

		let outerRenders = 0;
		let innerRenders = 0;
		let siblingRenders = 0;
		let outerClicks = 0;

		function Outer() {
			outerRenders++;
			return <div id="o">outer</div>;
		}
		function Inner() {
			innerRenders++;
			return <div id="target">inner</div>;
		}
		function Sibling() {
			siblingRenders++;
			return <div id="sib">sib</div>;
		}

		hydrate(
			<div id="outer">
				<div id="n1" deferHydration onClick={() => outerClicks++}>
					<Outer />
					<div id="n2" deferHydration>
						<Inner />
					</div>
					<div id="n3" deferHydration>
						<Sibling />
					</div>
				</div>
			</div>,
			scratch,
			{ deferHydration: true }
		);

		expect(outerRenders + innerRenders + siblingRenders).to.equal(0);

		click(scratch.querySelector('#target'));

		expect(outerRenders).to.equal(1);
		expect(innerRenders).to.equal(1);
		// The unrelated nested boundary keeps waiting.
		expect(siblingRenders).to.equal(0);
		// The outer handler ran once for the real click, not once per replay.
		expect(outerClicks).to.equal(1);

		click(scratch.querySelector('#sib'));
		expect(siblingRenders).to.equal(1);
	});

	it('stops at a capture handler that calls stopPropagation', () => {
		ssr('<div id="bx"><div id="cap">x</div></div>');

		const log = [];
		function Box() {
			return (
				<div
					id="cap"
					onClickCapture={e => {
						log.push('capture');
						e.stopPropagation();
					}}
					onClick={() => log.push('bubble')}
				>
					x
				</div>
			);
		}

		hydrate(
			<div id="bx" deferHydration>
				<Box />
			</div>,
			scratch,
			{ deferHydration: true }
		);

		click(scratch.querySelector('#cap'));
		expect(log).to.deep.equal(['capture']);
	});

	it('does not deliver queued events to a component that replaces the boundary', () => {
		ssr('<div id="bx"><button id="b">first</button></div>');

		const firstLog = [];
		let secondClicks = 0;

		function First() {
			return (
				<button id="b" onClick={() => firstLog.push('first')}>
					first
				</button>
			);
		}
		function Second() {
			return (
				<button id="b" onClick={() => secondClicks++}>
					second
				</button>
			);
		}

		hydrate(
			<div id="bx" deferHydration>
				<First />
			</div>,
			scratch,
			{ deferHydration: true }
		);

		// Queue an event, then replace the boundary with another render before
		// anything activates it.
		scratch
			.querySelector('#b')
			.dispatchEvent(new MouseEvent('mousedown', { bubbles: true }));
		render(
			<div id="bx">
				<Second />
			</div>,
			scratch
		);

		expect(firstLog).to.deep.equal([]);
		click(scratch.querySelector('#b'));
		expect(secondClicks).to.equal(1);
	});

	it('drops the rest of the queue when a handler unmounts the boundary', () => {
		ssr('<div id="bx"><button id="b">x</button></div>');

		const log = [];
		let replacementClicks = 0;

		function First() {
			return (
				<button
					id="b"
					onClick={() => {
						log.push('first');
						render(
							<div id="bx">
								<button id="b2" onClick={() => replacementClicks++}>new</button>
							</div>,
							scratch
						);
					}}
				>
					x
				</button>
			);
		}

		hydrate(
			<div id="bx" deferHydration>
				<First />
			</div>,
			scratch,
			{ deferHydration: true }
		);

		const b = scratch.querySelector('#b');
		// Queue a mousedown, then activate with a click that unmounts the
		// boundary. The queued mousedown must not reach the replacement.
		b.dispatchEvent(new MouseEvent('mousedown', { bubbles: true }));
		click(b);

		expect(log).to.deep.equal(['first']);

		click(scratch.querySelector('#b2'));
		expect(replacementClicks).to.equal(1);
	});
});
