const H = require('./harness.cjs');
const { assert, installDom, loadTomSelect, wait, setup, typeQuery, scrollDropdown, test, run } = H;

const dom = installDom();
const TomSelect = loadTomSelect();

// One-shot shouldLoadMore gate: each explicit requestMore() arms exactly one
// loadMoreIfNeeded evaluation; the predicate consumes the arm so the
// end-of-callback automatic check cannot cascade.
function withGate(options) {
	const gate = { armed: false };
	options.shouldLoadMore = function () {
		if (gate.armed) { gate.armed = false; return true; }
		return false;
	};
	return {
		options,
		requestMore(instance) {
			gate.armed = true;
			scrollDropdown(instance);
		},
	};
}

function pageData(query, page, size = 5, extras = {}) {
	const data = [];
	for (let i = 0; i < size; i++) {
		data.push(Object.assign({ value: `${query}-p${page}-i${i}`, text: `${query} page${page} item ${i}` }, extras));
	}
	return data;
}

test('harness sanity: first page then second page merge', async () => {
	const calls = [];
	const gate = withGate({
		maxOptions: null,
		firstUrl(q) { return { query: q, page: 0 }; },
		load(query, callback) {
			const url = this.getUrl(query);
			calls.push(url);
			const page = typeof url === 'object' ? url.page : 0;
			this.setNextUrl(query, { query, page: page + 1 });
			callback(pageData(url.query ?? query, page));
		},
	});
	const { instance } = setup(TomSelect, { options: gate.options });
	instance.open();
	await wait(5);
	typeQuery(instance, 'a');
	await wait(5);
	assert.equal(Object.keys(instance.options).length, 5);
	assert.deepEqual(calls, [{ query: 'a', page: 0 }]);

	gate.requestMore(instance);
	await wait(5);
	assert.equal(Object.keys(instance.options).length, 10);
	assert.deepEqual(calls, [{ query: 'a', page: 0 }, { query: 'a', page: 1 }]);
	assert.equal(instance.dropdown_content.querySelectorAll('.option').length, 11); // 10 + loading_more? cursor still set (page2 -> next 2)
	instance.destroy();
});

test('harness sanity: stale out-of-order callback for old query is discarded', async () => {
	const pending = {};
	const gate = withGate({
		maxOptions: null,
		firstUrl(q) { return { query: q, page: 0 }; },
		load(query, callback) {
			const url = this.getUrl(query);
			pending[query] = { url, callback, self: this };
		},
	});
	const { instance } = setup(TomSelect, { options: gate.options });
	instance.open();
	await wait(5);
	typeQuery(instance, 'ab');
	await wait(5);
	typeQuery(instance, 'abc');
	await wait(5);
	assert.equal(instance.loading, 2);

	// Resolve 'abc' first.
	pending['abc'].callback(pageData('abc', 0));
	await wait(5);
	assert.deepEqual(Object.keys(instance.options), pageData('abc', 0).map(o => o.value));

	// Late 'ab' response must not overwrite the menu.
	pending['ab'].callback(pageData('ab', 0));
	await wait(5);
	assert.deepEqual(Object.keys(instance.options), pageData('abc', 0).map(o => o.value));
	instance.destroy();
});

run();
