import { createElement, hydrate, render, Component, Fragment } from 'preact';
import { setupScratch, teardown, createEvent } from '../_util/helpers';
import { vi } from 'vitest';

/** @jsx createElement */

describe('hydrate() with defer: interaction', () => {
	/** @type {HTMLElement} */
	let scratch;

	// The queued events replay after the dispatch that captured them, in a
	// microtask. Let each test's queue drain before the next test starts.
	const drain = () => Promise.resolve();

	beforeEach(() => {
		scratch = setupScratch();
	});

	afterEach(async () => {
		await drain();
		teardown(scratch);
	});

	it('leaves a marked boundary on its server HTML until a click', async () => {
		scratch.innerHTML =
			'<section><button id="a">one</button><button id="b">two</button></section>';
		const clicks = [vi.fn(), vi.fn()];
		let renders = 0;

		function Counter() {
			renders++;
			return <button onClick={clicks[0]}>one</button>;
		}

		hydrate(
			<section hydrateOnInteraction>
				<Counter />
				<button onClick={clicks[1]}>two</button>
			</section>,
			scratch,
			{ defer: 'interaction' }
		);

		// The boundary's contents never rendered; the server HTML is untouched.
		expect(renders).toBe(0);
		expect(clicks[0]).not.toHaveBeenCalled();
		expect(scratch.innerHTML).toBe(
			'<section><button id="a">one</button><button id="b">two</button></section>'
		);

		scratch.querySelector('#a').click();
		await drain();
		expect(renders).toBe(1);
		expect(clicks[0]).toHaveBeenCalledOnce();
		expect(clicks[1]).not.toHaveBeenCalled();
	});

	it('does not dispatch the captured event a second time', async () => {
		scratch.innerHTML = '<section><button id="a">one</button></section>';
		const outer = vi.fn();
		const inner = vi.fn();
		document.addEventListener('click', outer);

		hydrate(
			<section hydrateOnInteraction>
				<button onClick={inner}>one</button>
			</section>,
			scratch,
			{ defer: 'interaction' }
		);

		try {
			scratch.querySelector('#a').click();
			await drain();
			// The listener outside the boundary saw the one real dispatch, and
			// the boundary's handler saw the replay. Neither ran twice.
			expect(outer).toHaveBeenCalledOnce();
			expect(inner).toHaveBeenCalledOnce();
		} finally {
			document.removeEventListener('click', outer);
		}
	});

	it('keeps the typed value and order across input then click', async () => {
		scratch.innerHTML =
			'<section><input id="field" value="old"><button id="go">go</button><p id="out">idle</p></section>';
		const log = [];

		hydrate(
			<section hydrateOnInteraction>
				<input id="field" onInput={e => log.push(['input', e.target.value])} />
				<button id="go" onClick={() => log.push(['click', 'go'])}>
					Go
				</button>
				<p id="out">idle</p>
			</section>,
			scratch,
			{ defer: 'interaction' }
		);

		const field = scratch.querySelector('#field');
		field.value = 'typed';
		field.dispatchEvent(createEvent('input'));

		// Nothing ran while the boundary was still waiting.
		expect(log).toHaveLength(0);

		scratch.querySelector('#go').click();
		await drain();

		expect(log).toEqual([
			['input', 'typed'],
			['click', 'go']
		]);
		expect(scratch.querySelector('#field').value).toBe('typed');
	});

	it('runs capture then bubble handlers once along the path', async () => {
		scratch.innerHTML =
			'<section><div id="middle"><button id="target">go</button></div></section>';
		const log = [];

		hydrate(
			<section
				hydrateOnInteraction
				onClickCapture={() => log.push('section-capture')}
				onClick={() => log.push('section-bubble')}
			>
				<div
					id="middle"
					onClickCapture={() => log.push('middle-capture')}
					onClick={() => log.push('middle-bubble')}
				>
					<button
						id="target"
						onClickCapture={() => log.push('target-capture')}
						onClick={() => log.push('target-bubble')}
					>
						go
					</button>
				</div>
			</section>,
			scratch,
			{ defer: 'interaction' }
		);

		scratch.querySelector('#target').click();
		await drain();

		expect(log).toEqual([
			'section-capture',
			'middle-capture',
			'target-capture',
			'target-bubble',
			'middle-bubble',
			'section-bubble'
		]);
	});

	it('honours stopPropagation from a capture handler', async () => {
		scratch.innerHTML =
			'<section><div id="middle"><button id="target">go</button></div></section>';
		const log = [];

		hydrate(
			<section hydrateOnInteraction>
				<div
					id="middle"
					onClickCapture={e => {
						log.push('capture');
						e.stopPropagation();
					}}
					onClick={() => log.push('bubble')}
				>
					<button id="target" onClick={() => log.push('target')}>
						go
					</button>
				</div>
			</section>,
			scratch,
			{ defer: 'interaction' }
		);

		scratch.querySelector('#target').click();
		await drain();

		// Capture stopped at #middle: nothing below and nothing bubbled.
		expect(log).toEqual(['capture']);
	});

	it('hydrates only the innermost boundary around the interaction', async () => {
		scratch.innerHTML =
			'<section id="outer"><div id="inner"><button id="a">inner</button></div><button id="b">outer</button></section>';
		const log = [];

		hydrate(
			<section
				id="outer"
				hydrateOnInteraction
				onClick={() => log.push('outer')}
			>
				<div id="inner" hydrateOnInteraction>
					<button id="a" onClick={() => log.push('inner')}>
						inner
					</button>
				</div>
				<button id="b">outer</button>
			</section>,
			scratch,
			{ defer: 'interaction' }
		);

		scratch.querySelector('#a').click();
		await drain();

		// Only div#inner activated. The outer boundary is still waiting, so its
		// handler never ran and #b is still server HTML.
		expect(log).toEqual(['inner']);
	});

	it('activates an outer boundary for a click outside the nested one', async () => {
		scratch.innerHTML =
			'<section id="outer"><div id="inner"><button id="a">inner</button></div><button id="b">outer</button></section>';
		const log = [];

		hydrate(
			<section
				id="outer"
				hydrateOnInteraction
				onClick={() => log.push('outer')}
			>
				<div id="inner" hydrateOnInteraction>
					<button id="a" onClick={() => log.push('inner')}>
						inner
					</button>
				</div>
				<button id="b">outer</button>
			</section>,
			scratch,
			{ defer: 'interaction' }
		);

		scratch.querySelector('#b').click();
		await drain();

		expect(log).toEqual(['outer']);
	});

	it('keeps a normal hydrate unchanged without the option', async () => {
		scratch.innerHTML = '<section><button id="a">one</button></section>';
		let clicks = 0;

		hydrate(
			<section hydrateOnInteraction>
				<button id="a" onClick={() => clicks++}>
					one
				</button>
			</section>,
			scratch
		);

		scratch.querySelector('#a').click();
		await drain();
		expect(clicks).toBe(1);
	});

	it('finds a boundary from its data attribute in skipped server HTML', async () => {
		scratch.innerHTML =
			'<main><div data-hydrate="interaction"><button id="a">one</button></div></main>';
		const calls = [];

		// The outer markup is known to the tree, the inner div only to the
		// server HTML and its attribute.
		hydrate(
			<main>
				<div data-hydrate="interaction">
					<button id="a" onClick={() => calls.push('div')}>
						one
					</button>
				</div>
			</main>,
			scratch,
			{ defer: 'interaction' }
		);

		scratch.querySelector('#a').click();
		await drain();
		expect(calls).toEqual(['div']);
	});

	it('drops queued events when the boundary is unmounted', async () => {
		scratch.innerHTML =
			'<aside><section id="b"><button id="a">one</button></section></aside>';
		const calls = [];

		function Boundary(props) {
			return (
				<section id="b" hydrateOnInteraction>
					<button onClick={() => calls.push(props.name)}>one</button>
				</section>
			);
		}

		const app = name => (
			<aside>
				<Boundary name={name} />
			</aside>
		);

		hydrate(app('first'), scratch, { defer: 'interaction' });

		scratch.querySelector('#a').click();
		// Replace the boundary before its microtask runs.
		render(app('second'), scratch);

		await drain();
		expect(calls).toEqual([]);
	});

	it('replays nothing into a replacement component after a render swap', async () => {
		scratch.innerHTML =
			'<aside><section id="b"><button id="a">one</button></section></aside>';
		const calls = [];

		function First() {
			return (
				<section id="b" hydrateOnInteraction>
					<button onClick={() => calls.push('first')}>one</button>
				</section>
			);
		}
		function Second() {
			return (
				<section id="b" hydrateOnInteraction>
					<button onClick={() => calls.push('second')}>one</button>
				</section>
			);
		}

		hydrate(
			<aside>
				<First />
			</aside>,
			scratch,
			{ defer: 'interaction' }
		);

		scratch.querySelector('#a').click();
		render(
			<aside>
				<Second />
			</aside>,
			scratch
		);

		await drain();
		// Neither the old nor the new component sees the click: the boundary
		// that queued it no longer owns the position.
		expect(calls).toEqual([]);
	});

	it('lets the first handler unmount the boundary without replaying further', async () => {
		scratch.innerHTML =
			'<aside><section id="b"><button id="a">one</button></section></aside>';
		const calls = [];
		let setOpen;

		class App extends Component {
			constructor(props) {
				super(props);
				this.state = { open: true };
				setOpen = open => this.setState({ open });
			}
			render() {
				return (
					<aside>
						{this.state.open ? (
							<section id="b" hydrateOnInteraction>
								<button
									id="a"
									onClick={() => {
										calls.push('first');
										setOpen(false);
									}}
								>
									one
								</button>
							</section>
						) : (
							<div id="replacement" onClick={() => calls.push('replacement')}>
								replacement
							</div>
						)}
					</aside>
				);
			}
		}

		hydrate(<App />, scratch, { defer: 'interaction' });

		scratch.querySelector('#a').click();
		await drain();
		await drain();

		expect(calls).toEqual(['first']);
		expect(scratch.innerHTML).toBe(
			'<aside><div id="replacement">replacement</div></aside>'
		);
	});
});
