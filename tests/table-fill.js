/**
 * Target cases for `table.compositionFill` — multi-cell IME composition fill.
 * run receives { assert, create }; `create(options)` builds a real editor with the table plugin.
 */

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

const TABLE_2x2 =
	'<table><tbody><tr><td><div>A</div></td><td><div>B</div></td></tr><tr><td><div>C</div></td><td><div>D</div></td></tr></tbody></table><p>outside</p>';
const TABLE_MERGED =
	'<table><tbody><tr><td rowspan="2"><div>A</div></td><td><div>B</div></td><td><div>C</div></td></tr><tr><td><div>D</div></td><td><div>E</div></td></tr></tbody></table><p>outside</p>';

/**
 * Happy DOM maps `CompositionEvent` to a plain `Event`, so `data` must be injected.
 * @param {string} type Event type
 * @param {string} data Composition data
 */
function compEvent(type, data) {
	const e = new CompositionEvent(type, { bubbles: true, data });
	if (e.data !== data) Object.defineProperty(e, 'data', { value: data });
	return e;
}

/**
 * @param {HTMLElement} ww Wysiwyg element
 * @param {string} data Candidate text
 */
function composingInput(ww, data) {
	ww.dispatchEvent(new InputEvent('input', { bubbles: true, inputType: 'insertCompositionText', data, isComposing: true }));
}

async function setup(create, options, html) {
	const editor = create({ table: { compositionFill: true }, ...options });
	await sleep(80);
	const $ = editor.$;
	$.html.set(html);
	const ww = $.frameContext.get('wysiwyg');
	return { editor, $, ww, table: $.plugins.table };
}

/**
 * Selects a cell rectangle through the plugin's own selection service (same path as drag/shift selection).
 */
function selectCells($, table, ww, fixed, active) {
	table.selectionService.initCellSelection(fixed);
	table.setState('selectedCell', active);
	table.selectionService.setMultiCells(fixed, active);
	table.setState('selectedCells', [...ww.querySelectorAll('.se-selected-table-cell')]);
	$.selection.setRange(fixed.firstElementChild, 0, fixed.firstElementChild, 0);
}

function selectedTexts(ww) {
	return [...ww.querySelectorAll('.se-selected-table-cell')].map((c) => c.textContent);
}

function cellTexts(ww) {
	return [...ww.querySelectorAll('td')].map((c) => c.textContent);
}

function rootOf($) {
	return $.history.getRootStack()[$.store.get('rootKey')];
}

/** @type {Array<{group: string, name: string, run: (ctx: *) => Promise<void>}>} */
export default [
	// ---------------------------------------------------------- preedit ----------------------------------------------------------
	{
		group: 'preedit',
		name: 'candidate replaces active cell wholesale; commit fills every frozen cell once (input-before-compositionend tail)',
		async run({ assert, create }) {
			const { editor, $, ww, table } = await setup(create, {}, TABLE_2x2);
			const cells = [...ww.querySelectorAll('td')];
			selectCells($, table, ww, cells[0], cells[3]);
			const rootKey = $.store.get('rootKey');
			const indexBefore = rootOf($).index;

			ww.dispatchEvent(compEvent('compositionstart', ''));
			assert.ok(table.compositionFillService.isActive(), 'session takes over a 4-cell selection');
			assert.equal(cells[3].innerHTML, '<div><br></div>', 'preedit replaces the active cell content');
			assert.equal(cells[0].innerHTML, '<div>A</div>', 'sibling cells keep their content during preedit');

			ww.dispatchEvent(compEvent('compositionupdate', '候'));
			assert.equal(cells[3].textContent, '候', 'first candidate previewed in the active cell');
			ww.dispatchEvent(compEvent('compositionupdate', '候选'));
			assert.equal(cells[3].textContent, '候选', 'candidate updates replace the whole preview');
			composingInput(ww, '候选人');
			assert.equal(cells[3].textContent, '候选人', 'composing input updates the candidate');
			assert.equal(cells[1].innerHTML, '<div>B</div>', 'siblings still untouched before commit');

			// tail (a): the last input arrives before compositionend
			ww.dispatchEvent(compEvent('compositionend', '候选人'));
			assert.ok(!table.compositionFillService.isActive(), 'session ends on commit');
			for (const td of ww.querySelectorAll('td')) {
				assert.equal(td.innerHTML, '<div>候选人</div>', 'every frozen cell becomes one default paragraph');
			}
			assert.equal(ww.querySelectorAll('td').length, 4, 'table structure preserved');
			assert.equal(ww.querySelector('p').textContent, 'outside', 'content outside the table untouched');
			assert.equal(rootOf($).index, indexBefore + 1, 'the whole fill is a single history entry');
			assert.equal(selectedTexts(ww).length, 4, 'selection highlight kept after commit');

			editor.destroy();
		},
	},
	{
		group: 'preedit',
		name: 'Escape and empty compositionend.data cancel: active cell rich text and selection restored, no history change',
		async run({ assert, create }) {
			const { editor, $, ww, table } = await setup(
				create,
				{},
				'<table><tbody><tr><td><div><em>A</em></div></td><td><div><strong>B</strong></div></td></tr></tbody></table>',
			);
			const cells = [...ww.querySelectorAll('td')];
			selectCells($, table, ww, cells[0], cells[1]);

			// --- Escape cancel ---
			let root = rootOf($);
			const indexBefore = root.index;
			const lengthBefore = root.value.length;
			ww.dispatchEvent(compEvent('compositionstart', ''));
			ww.dispatchEvent(compEvent('compositionupdate', '临时'));
			assert.equal(cells[1].textContent, '临时', 'candidate visible before cancel');
			ww.dispatchEvent(new KeyboardEvent('keydown', { bubbles: true, code: 'Escape', key: 'Escape' }));
			assert.ok(!table.compositionFillService.isActive(), 'Escape ends the session');
			assert.equal(cells[1].innerHTML, '<div><strong>B</strong></div>', 'active cell rich text restored');
			assert.equal(cells[0].innerHTML, '<div><em>A</em></div>', 'sibling cell untouched');
			assert.deepEqual(selectedTexts(ww), ['A', 'B'], 'original selection highlight restored');
			root = rootOf($);
			assert.equal(root.index, indexBefore, 'cancel pushes no history entry');
			assert.equal(root.value.length, lengthBefore, 'cancel leaves the stack length unchanged');

			// --- empty data cancel ---
			ww.dispatchEvent(compEvent('compositionstart', ''));
			ww.dispatchEvent(compEvent('compositionupdate', '再次'));
			ww.dispatchEvent(compEvent('compositionend', ''));
			assert.ok(!table.compositionFillService.isActive(), 'empty data ends the session');
			assert.equal(cells[1].innerHTML, '<div><strong>B</strong></div>', 'empty commit restores the active cell');
			root = rootOf($);
			assert.equal(root.index, indexBefore, 'empty commit adds no undo step');
			assert.equal(root.value.length, lengthBefore, 'empty commit leaves the stack unchanged');

			editor.destroy();
		},
	},
	{
		group: 'preedit',
		name: 'blur cancels an unconfirmed fill',
		async run({ assert, create }) {
			const { editor, $, ww, table } = await setup(create, {}, TABLE_2x2);
			const cells = [...ww.querySelectorAll('td')];
			selectCells($, table, ww, cells[0], cells[3]);
			const lengthBefore = rootOf($).value.length;

			ww.dispatchEvent(compEvent('compositionstart', ''));
			ww.dispatchEvent(compEvent('compositionupdate', '半路'));
			assert.equal(cells[3].textContent, '半路', 'candidate visible before blur');
			ww.dispatchEvent(new Event('blur'));
			assert.ok(!table.compositionFillService.isActive(), 'blur ends the session');
			assert.equal(cells[3].innerHTML, '<div>D</div>', 'active cell restored on blur');
			assert.equal(rootOf($).value.length, lengthBefore, 'blur cancel adds no history');

			editor.destroy();
		},
	},
	{
		group: 'preedit',
		name: 'drag/shift re-selection and structural operations are blocked during composition, restored after',
		async run({ assert, create }) {
			const { editor, $, ww, table } = await setup(create, {}, TABLE_2x2);
			const cells = [...ww.querySelectorAll('td')];
			selectCells($, table, ww, cells[0], cells[3]);

			ww.dispatchEvent(compEvent('compositionstart', ''));
			ww.dispatchEvent(compEvent('compositionupdate', '锁'));

			// drag/shift re-selection attempts must not move the frozen range
			cells[1].dispatchEvent(new MouseEvent('mousedown', { bubbles: true }));
			await sleep(30);
			table.onKeyDown({ event: { code: 'ShiftLeft', shiftKey: true }, range: null, line: null });
			assert.equal(table.state.fixedCell, cells[0], 'frozen fixed end unchanged');
			assert.deepEqual(
				[...ww.querySelectorAll('.se-selected-table-cell')],
				cells,
				'frozen highlight unchanged',
			);

			// structural operations are rejected while unconfirmed
			table.cellService.mergeCells(table.state.selectedCells);
			assert.equal(ww.querySelectorAll('td').length, 4, 'merge blocked during composition');
			table.controllerAction({ getAttribute: () => 'merge' });
			assert.equal(ww.querySelectorAll('td').length, 4, 'controller merge blocked during composition');
			const tableEl = table.state.selectedTable;
			assert.equal(table.reorderService.move(tableEl, { start: 0, end: 0 }, 2, true), false, 'row drag blocked');
			assert.equal(tableEl.rows[0].cells[0].textContent, 'A', 'row order unchanged');
			table.gridService.editTable('row', 'down');
			assert.equal(tableEl.rows.length, 2, 'row insertion blocked during composition');

			// after cancel the operations work again
			ww.dispatchEvent(new KeyboardEvent('keydown', { bubbles: true, code: 'Escape', key: 'Escape' }));
			table.setCellInfo(table.state.fixedCell, true);
			table.cellService.mergeCells(table.state.selectedCells);
			assert.equal(ww.querySelectorAll('td').length, 1, 'merge works again after the session ends');

			editor.destroy();
		},
	},

	// ---------------------------------------------------------- geometry ----------------------------------------------------------
	{
		group: 'geometry',
		name: 'reverse selection over merged cells fills each physical cell once, direction preserved',
		async run({ assert, create }) {
			const { editor, $, ww, table } = await setup(create, {}, TABLE_MERGED);
			const cells = [...ww.querySelectorAll('td')];
			// reverse rectangle: fixed = D (row 2), active = A (rowspan 2 cell)
			selectCells($, table, ww, cells[3], cells[0]);
			assert.deepEqual(selectedTexts(ww), ['A', 'B', 'D'], 'merged rectangle closure before composition');

			ww.dispatchEvent(compEvent('compositionstart', ''));
			assert.ok(table.compositionFillService.isActive(), 'session starts on reverse merged selection');
			ww.dispatchEvent(compEvent('compositionupdate', '好'));
			assert.equal(cells[0].textContent, '好', 'preedit lives in the active end (A)');
			assert.equal(cells[1].textContent, 'B', 'B untouched before commit');
			assert.equal(cells[3].textContent, 'D', 'D untouched before commit');

			ww.dispatchEvent(compEvent('compositionend', '好'));
			assert.equal(cells[0].innerHTML, '<div>好</div>', 'merged cell filled exactly once');
			assert.equal(cells[0].children.length, 1, 'merged cell holds a single paragraph');
			assert.equal(cells[0].rowSpan, 2, 'rowspan preserved');
			assert.deepEqual(cellTexts(ww), ['好', '好', 'C', '好', 'E'], 'only the frozen cells were filled');
			assert.ok(table.state.fixedCell === cells[3] && table.state.selectedCell === cells[0], 'fixed/active direction kept');

			$.history.undo();
			assert.deepEqual(cellTexts(ww), ['A', 'B', 'C', 'D', 'E'], 'undo restores every frozen cell');
			assert.equal(ww.querySelector('td').rowSpan, 2, 'undo keeps the rowspan');
			let live = [...ww.querySelectorAll('td')];
			assert.ok(table.state.fixedCell === live[3] && table.state.selectedCell === live[0], 'undo restores direction on rebuilt nodes');
			assert.deepEqual(selectedTexts(ww), ['A', 'B', 'D'], 'undo restores the logical selection');

			$.history.redo();
			assert.deepEqual(cellTexts(ww), ['好', '好', 'C', '好', 'E'], 'redo restores the fill');
			live = [...ww.querySelectorAll('td')];
			assert.ok(table.state.fixedCell === live[3] && table.state.selectedCell === live[0], 'redo restores direction');
			assert.deepEqual(selectedTexts(ww), ['好', '好', '好'], 'redo restores the highlight');

			editor.destroy();
		},
	},
	{
		group: 'geometry',
		name: 'single-cell selection and disabled option leave composition to the native behavior',
		async run({ assert, create }) {
			// option on, but only one cell selected
			const one = await setup(create, {}, TABLE_2x2);
			const cells = [...one.ww.querySelectorAll('td')];
			one.table.selectionService.initCellSelection(cells[0]);
			one.ww.dispatchEvent(compEvent('compositionstart', ''));
			assert.ok(!one.table.compositionFillService.isActive(), 'no session for a single cell');
			one.ww.dispatchEvent(compEvent('compositionupdate', '单'));
			one.ww.dispatchEvent(compEvent('compositionend', '单'));
			assert.equal(cells[0].innerHTML, '<div>A</div>', 'single-cell composition is not taken over');
			one.editor.destroy();

			// option off entirely
			const off = await setup(create, { table: { compositionFill: false } }, TABLE_2x2);
			const offCells = [...off.ww.querySelectorAll('td')];
			selectCells(off.$, off.table, off.ww, offCells[0], offCells[3]);
			assert.equal(off.table.compositionFillService, null, 'no service when the option is off');
			off.ww.dispatchEvent(compEvent('compositionstart', ''));
			off.ww.dispatchEvent(compEvent('compositionend', '关'));
			assert.deepEqual(cellTexts(off.ww), ['A', 'B', 'C', 'D'], 'composition ignored when the option is off');
			off.editor.destroy();
		},
	},

	// ---------------------------------------------------------- history ----------------------------------------------------------
	{
		group: 'history',
		name: 'trailing non-composing input with the same data neither re-fills nor adds history (compositionend-first tail)',
		async run({ assert, create }) {
			const { editor, $, ww, table } = await setup(create, {}, TABLE_2x2);
			const cells = [...ww.querySelectorAll('td')];
			selectCells($, table, ww, cells[0], cells[3]);

			ww.dispatchEvent(compEvent('compositionstart', ''));
			ww.dispatchEvent(compEvent('compositionupdate', 'a<b&c'));
			// tail (b): compositionend first, then a non-composing input carrying the same data
			ww.dispatchEvent(compEvent('compositionend', 'a<b&c'));
			for (const td of ww.querySelectorAll('td')) {
				assert.equal(td.textContent, 'a<b&c', 'final text committed');
				assert.equal(td.innerHTML, '<div>a&lt;b&amp;c</div>', '`<` and `&` are shown literally');
			}

			const root = rootOf($);
			const indexAfterCommit = root.index;
			const lengthAfterCommit = root.value.length;
			ww.dispatchEvent(new InputEvent('input', { bubbles: true, inputType: 'insertText', data: 'a<b&c' }));
			await sleep(90);
			for (const td of ww.querySelectorAll('td')) {
				assert.equal(td.innerHTML, '<div>a&lt;b&amp;c</div>', 'trailing input does not double-fill');
			}
			assert.equal(root.index, indexAfterCommit, 'trailing input adds no history entry');
			assert.equal(root.value.length, lengthAfterCommit, 'history stack length unchanged');

			editor.destroy();
		},
	},
	{
		group: 'history',
		name: 'undo restores cells and logical selection; merge after undo operates on the current cells',
		async run({ assert, create }) {
			const { editor, $, ww, table } = await setup(create, {}, TABLE_2x2);
			const cells = [...ww.querySelectorAll('td')];
			selectCells($, table, ww, cells[0], cells[3]);

			ww.dispatchEvent(compEvent('compositionstart', ''));
			ww.dispatchEvent(compEvent('compositionupdate', '文'));
			ww.dispatchEvent(compEvent('compositionend', '文'));
			assert.deepEqual(cellTexts(ww), ['文', '文', '文', '文'], 'fill committed');

			$.history.undo();
			assert.deepEqual(cellTexts(ww), ['A', 'B', 'C', 'D'], 'one undo restores every cell');
			assert.equal(selectedTexts(ww).length, 4, 'logical selection highlight restored');
			assert.equal(table.state.selectedCells.length, 4, 'plugin selection state restored');
			let live = [...ww.querySelectorAll('td')];
			assert.ok(table.state.fixedCell === live[0] && table.state.selectedCell === live[3], 'state references the rebuilt cells');

			// keep operating: merge the restored selection (works on current, not detached, cells)
			table.setCellInfo(table.state.fixedCell, true);
			table.cellService.mergeCells(table.state.selectedCells);
			assert.equal(ww.querySelectorAll('td').length, 1, 'merge runs on the restored selection');
			const merged = ww.querySelector('td');
			assert.ok(merged.colSpan === 2 && merged.rowSpan === 1, 'merged cell spans both columns');
			assert.ok(merged.textContent.includes('A') && merged.textContent.includes('D'), 'merged content from current cells');

			$.history.undo();
			assert.equal(ww.querySelectorAll('td').length, 4, 'undo of the merge restores the cells');
			assert.deepEqual(cellTexts(ww), ['A', 'B', 'C', 'D'], 'cell contents survive the merge undo');
			$.history.redo();
			assert.equal(ww.querySelectorAll('td').length, 1, 'redo re-applies the merge');

			editor.destroy();
		},
	},
	{
		group: 'history',
		name: 'edits before and after the fill keep their own undo steps',
		async run({ assert, create }) {
			const { editor, $, ww, table } = await setup(create, {}, TABLE_2x2);

			// pre-existing normal edit
			let text = ww.querySelector('p').firstChild;
			$.selection.setRange(text, 7, text, 7);
			$.history.push(false);
			text.data = 'outside!';
			$.selection.setRange(text, 8, text, 8);
			ww.dispatchEvent(new InputEvent('input', { bubbles: true, inputType: 'insertText', data: '!' }));
			await sleep(90);
			assert.equal(ww.querySelector('p').textContent, 'outside!', 'normal input before the fill');

			// the fill
			const cells = [...ww.querySelectorAll('td')];
			selectCells($, table, ww, cells[0], cells[3]);
			ww.dispatchEvent(compEvent('compositionstart', ''));
			ww.dispatchEvent(compEvent('compositionupdate', '填'));
			ww.dispatchEvent(compEvent('compositionend', '填'));
			assert.deepEqual(cellTexts(ww), ['填', '填', '填', '填'], 'fill committed');

			// normal input after the fill
			text = ww.querySelector('p').firstChild;
			$.selection.setRange(text, 8, text, 8);
			text.data = 'outside!?';
			$.selection.setRange(text, 9, text, 9);
			ww.dispatchEvent(new InputEvent('input', { bubbles: true, inputType: 'insertText', data: '?' }));
			await sleep(90);
			assert.equal(ww.querySelector('p').textContent, 'outside!?', 'normal input after the fill');

			$.history.undo();
			assert.equal(ww.querySelector('p').textContent, 'outside!', 'post-fill typing is its own undo step');
			assert.deepEqual(cellTexts(ww), ['填', '填', '填', '填'], 'fill survives the typing undo');
			$.history.undo();
			assert.deepEqual(cellTexts(ww), ['A', 'B', 'C', 'D'], 'fill undone as one step');
			assert.equal(ww.querySelector('p').textContent, 'outside!', 'pre-fill typing still intact');
			$.history.undo();
			assert.equal(ww.querySelector('p').textContent, 'outside', 'pre-existing history not swallowed');
			$.history.redo();
			$.history.redo();
			assert.deepEqual(cellTexts(ww), ['填', '填', '填', '填'], 'redo restores the fill');
			assert.equal(selectedTexts(ww).length, 4, 'redo restores the logical selection');

			editor.destroy();
		},
	},
	{
		group: 'history',
		name: 'two editor instances do not affect each other',
		async run({ assert, create }) {
			const a = await setup(create, {}, TABLE_2x2);
			const b = await setup(create, {}, TABLE_2x2);

			// start a fill session in A
			const aCells = [...a.ww.querySelectorAll('td')];
			selectCells(a.$, a.table, a.ww, aCells[0], aCells[3]);
			a.ww.dispatchEvent(compEvent('compositionstart', ''));
			a.ww.dispatchEvent(compEvent('compositionupdate', '甲'));
			assert.equal(aCells[3].textContent, '甲', 'candidate visible in A');

			// normal typing in B
			const bText = b.ww.querySelector('p').firstChild;
			b.$.selection.setRange(bText, 7, bText, 7);
			b.$.history.push(false);
			bText.data = 'outside@B';
			b.$.selection.setRange(bText, 9, bText, 9);
			b.ww.dispatchEvent(new InputEvent('input', { bubbles: true, inputType: 'insertText', data: '@B' }));
			await sleep(90);
			assert.equal(b.ww.querySelector('p').textContent, 'outside@B', 'B accepts its own input');
			assert.ok(a.table.compositionFillService.isActive(), 'A session survives B activity');
			assert.deepEqual(
				cellTexts(a.ww).slice(0, 3),
				['A', 'B', 'C'],
				'A frozen siblings untouched by B',
			);

			// composition events on B (no selection there) do nothing to either instance
			b.ww.dispatchEvent(compEvent('compositionstart', ''));
			b.ww.dispatchEvent(compEvent('compositionend', '乙'));
			assert.deepEqual(cellTexts(b.ww), ['A', 'B', 'C', 'D'], 'B table unchanged');
			assert.ok(a.table.compositionFillService.isActive(), 'A session unaffected by B composition');

			// commit in A
			a.ww.dispatchEvent(compEvent('compositionend', '甲'));
			assert.deepEqual(cellTexts(a.ww), ['甲', '甲', '甲', '甲'], 'A filled on commit');
			assert.deepEqual(cellTexts(b.ww), ['A', 'B', 'C', 'D'], 'B table not affected by A commit');

			// histories are independent
			b.$.history.undo();
			assert.equal(b.ww.querySelector('p').textContent, 'outside', 'B undoes its own typing');
			assert.deepEqual(cellTexts(a.ww), ['甲', '甲', '甲', '甲'], 'A untouched by B undo');
			a.$.history.undo();
			assert.deepEqual(cellTexts(a.ww), ['A', 'B', 'C', 'D'], 'A undoes its own fill');
			assert.equal(b.ww.querySelector('p').textContent, 'outside', 'B untouched by A undo');

			a.editor.destroy();
			b.editor.destroy();
		},
	},
	{
		group: 'history',
		name: 'destroy releases the session and late composition events change nothing',
		async run({ assert, create }) {
			const { editor, $, ww, table } = await setup(create, {}, TABLE_2x2);
			const cells = [...ww.querySelectorAll('td')];
			selectCells($, table, ww, cells[0], cells[3]);
			ww.dispatchEvent(compEvent('compositionstart', ''));
			ww.dispatchEvent(compEvent('compositionupdate', '迟'));
			assert.equal(cells[3].textContent, '迟', 'candidate visible before destroy');

			editor.destroy();
			assert.equal(table.compositionFillService, null, 'service released on destroy');

			// late events must not throw or commit the fill
			ww.dispatchEvent(compEvent('compositionend', '迟'));
			ww.dispatchEvent(compEvent('compositionupdate', '迟'));
			ww.dispatchEvent(new KeyboardEvent('keydown', { bubbles: true, code: 'Escape', key: 'Escape' }));
			assert.deepEqual(cellTexts(ww), ['A', 'B', 'C', '迟'], 'late composition events change nothing');
		},
	},
];
