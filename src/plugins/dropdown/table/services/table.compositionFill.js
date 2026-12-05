import { dom, keyCodeMap } from '../../../../helper';
import { getNodeFromPath, getNodePath } from '../../../../helper/dom/domQuery';
import { SELECTED_CELL_CLASS } from '../shared/table.constants';

/**
 * @typedef {Object} CompositionFillSession
 * @property {HTMLTableElement} table The table owning the frozen selection.
 * @property {HTMLTableCellElement[]} cells Frozen cell set (merged cells appear once).
 * @property {HTMLTableCellElement} fixed The fixed (anchor) end of the selection.
 * @property {HTMLTableCellElement} active The active (moving) end — preedit happens here.
 * @property {string} activeHTML The active cell's original rich HTML (restored on cancel).
 * @property {{row: number, cell: number}} fixedPos Logical position of the fixed cell.
 * @property {{row: number, cell: number}} activePos Logical position of the active cell.
 * @property {number[]} tablePath `getNodePath` of the table, for relocation after history restores.
 * @property {*} rootKey Frame root key owning the history stack.
 * @property {number} beforeIndex History stack index of the pre-fill snapshot.
 * @property {string} beforeContent History content of the pre-fill snapshot.
 */

/**
 * @description Multi-cell composition fill ("select a rectangle, type once with an IME, fill every cell").
 * - Lives entirely inside the table plugin and is only created when the `table.compositionFill` option is on.
 * - Freezes the current multi-cell selection on `compositionstart`; the candidate is previewed only in the
 * active-end cell (wholesale replacement); on commit every frozen cell becomes one default paragraph with the
 * final plain text; empty `compositionend.data` or Escape cancels and restores the active cell.
 * - The whole fill is a single local history transaction: candidate updates never enter the stack, one undo
 * restores every cell plus the logical cell selection (fixed/active direction included), redo re-applies both.
 */
export class TableCompositionFillService {
	#main;
	#$;

	/** @type {?CompositionFillSession} */
	#session = null;

	/**
	 * Last committed transaction — used to re-establish the logical cell selection
	 * after history undo/redo rebuilds the DOM.
	 * @type {?{
	 * 	rootKey: *,
	 * 	beforeIndex: number, beforeContent: string,
	 * 	afterIndex: number, afterContent: string,
	 * 	tablePath: number[],
	 * 	fixedPos: {row: number, cell: number},
	 * 	activePos: {row: number, cell: number},
	 * }}
	 */
	#tx = null;

	/** @type {Array<?SunEditor.Event.Info>} */
	#events = [];

	/** @type {?{undo: () => void, redo: () => void}} */
	#patchedHistory = null;

	#destroyed = false;

	/**
	 * @param {import('../index').default} main Table index
	 */
	constructor(main) {
		this.#main = main;
		this.#$ = main.$;
	}

	/**
	 * @description Whether an unconfirmed composition fill session is in progress.
	 * @returns {boolean}
	 */
	isActive() {
		return this.#session !== null;
	}

	/**
	 * @description Registers the composition listeners on the wysiwyg area and wraps
	 * `history.undo/redo` so the logical cell selection survives history restores.
	 * Called once from the plugin's `init` hook.
	 */
	init() {
		const wysiwyg = this.#$.frameContext.get('wysiwyg');
		const eventManager = this.#$.eventManager;

		this.#events.push(
			eventManager.addEvent(wysiwyg, 'compositionstart', this.#OnCompositionStart.bind(this)),
			eventManager.addEvent(wysiwyg, 'compositionupdate', this.#OnCompositionUpdate.bind(this)),
			eventManager.addEvent(wysiwyg, 'compositionend', this.#OnCompositionEnd.bind(this)),
			eventManager.addEvent(wysiwyg, 'input', this.#OnInput.bind(this)),
			eventManager.addEvent(wysiwyg, 'keydown', this.#OnKeyDown.bind(this)),
			eventManager.addEvent(wysiwyg, 'blur', this.#OnBlur.bind(this)),
		);

		// history.undo/redo are closure functions shared by every caller (toolbar, shortcut, API) —
		// wrapping the bag methods intercepts all of them for this editor instance only.
		const history = this.#$.history;
		const undo = history.undo;
		const redo = history.redo;
		history.undo = () => {
			undo();
			this.#AfterHistoryNav();
		};
		history.redo = () => {
			redo();
			this.#AfterHistoryNav();
		};
		this.#patchedHistory = { undo, redo };
	}

	/**
	 * @description Releases the session and every resource. Late composition events must not
	 * mutate content after the editor is destroyed.
	 */
	destroy() {
		this.#destroyed = true;
		this.#session = null;
		this.#tx = null;

		try {
			if (this.#patchedHistory) {
				const history = this.#$.history;
				history.undo = this.#patchedHistory.undo;
				history.redo = this.#patchedHistory.redo;
				this.#patchedHistory = null;
			}
			for (let i = 0; i < this.#events.length; i++) {
				this.#$.eventManager.removeEvent(this.#events[i]);
			}
		} catch (error) {
			console.warn('[SUNEDITOR.table.compositionFill.destroy]', error);
		}
		this.#events = [];
	}

	/**
	 * @description Reads the current multi-cell selection. Returns `null` unless at least two
	 * different cells are highlighted (single-cell input keeps the native behavior).
	 * @returns {?{table: HTMLTableElement, cells: HTMLTableCellElement[], fixed: HTMLTableCellElement, active: HTMLTableCellElement}}
	 */
	#collectSelection() {
		const state = this.#main.state;
		// derive the table from the live highlight inside this frame — state references can be stale
		const wysiwyg = this.#$.frameContext.get('wysiwyg');
		const anchor = wysiwyg.querySelector('.' + SELECTED_CELL_CLASS);
		const table = anchor?.closest('table');
		if (!table) return null;

		const cells = Array.from(table.querySelectorAll('.' + SELECTED_CELL_CLASS));
		if (cells.length < 2) return null;

		const fixed = state.fixedCell;
		if (!fixed || !cells.includes(fixed)) return null;

		let active = state.selectedCell;
		if (!active || !cells.includes(active)) {
			active = cells[cells.length - 1] === fixed ? cells[0] : cells[cells.length - 1];
		}
		if (active === fixed) return null;

		return { table, cells, fixed, active };
	}

	/**
	 * @param {CompositionEvent} e
	 */
	#OnCompositionStart(e) {
		if (this.#destroyed || this.#session) return;

		const selection = this.#collectSelection();
		if (!selection) return;

		const { table, cells, fixed, active } = selection;
		const $ = this.#$;
		const rootKey = $.store.get('rootKey');

		// keep the plugin state in sync with the live highlight (mirrors `OffCellMultiSelect`)
		this.#main.setState('selectedCells', cells);
		this.#main.setState('selectedCell', active);

		// flush any pending debounced push so the pre-fill state is the stack top
		// (a forced push here would add a noise entry that a cancel could not take back)
		const selectionService = this.#main.selectionService;
		selectionService.deleteStyleSelectedCells(true);
		$.history.check(rootKey, $.store.get('_range'));
		selectionService.recallStyleSelectedCells();

		const root = $.history.getRootStack()[rootKey];
		const beforeIndex = root.index;
		const beforeContent = root.value[beforeIndex]?.content;

		// candidate updates must never enter the history stack
		$.history.pause();

		this.#session = {
			table,
			cells,
			fixed,
			active,
			activeHTML: active.innerHTML,
			fixedPos: { row: fixed.parentNode.rowIndex, cell: fixed.cellIndex },
			activePos: { row: active.parentNode.rowIndex, cell: active.cellIndex },
			tablePath: getNodePath(table, null, null),
			rootKey,
			beforeIndex,
			beforeContent,
		};

		this.#renderPreedit(e.data || '');
	}

	/**
	 * @param {CompositionEvent} e
	 */
	#OnCompositionUpdate(e) {
		if (!this.#session || this.#destroyed) return;
		this.#renderPreedit(e.data || '');
	}

	/**
	 * @param {InputEvent} e
	 */
	#OnInput(e) {
		if (!this.#session || this.#destroyed) return;
		// only composing input updates the candidate; a trailing non-composing input
		// (same data, after `compositionend`) finds no session and changes nothing.
		if (!e.isComposing) return;
		this.#renderPreedit(e.data || '');
	}

	/**
	 * @param {CompositionEvent} e
	 */
	#OnCompositionEnd(e) {
		const session = this.#session;
		if (!session || this.#destroyed) return;

		if (e.data) this.#commit(e.data);
		else this.#cancel();
	}

	/**
	 * @param {KeyboardEvent} e
	 */
	#OnKeyDown(e) {
		if (!this.#session || this.#destroyed) return;
		if (!keyCodeMap.isEsc(e.code)) return;

		e.preventDefault();
		e.stopPropagation();
		this.#cancel();
	}

	/**
	 * @description Blur cancels an unconfirmed fill.
	 */
	#OnBlur() {
		if (!this.#session || this.#destroyed) return;
		this.#cancel();
	}

	/**
	 * @description Replaces the whole content of the active-end cell with one default paragraph
	 * holding the candidate text. Sibling cells stay untouched until commit.
	 * @param {string} text Candidate text
	 */
	#renderPreedit(text) {
		const div = dom.utils.createElement('DIV');
		if (text) div.textContent = text;
		else div.innerHTML = '<br>';
		this.#session.active.replaceChildren(div);
	}

	/**
	 * @description Fills every frozen cell with one default paragraph of the final plain text and
	 * records the fill as a single history entry.
	 * @param {string} text Final committed text
	 */
	#commit(text) {
		const session = this.#session;
		this.#session = null;

		const $ = this.#$;
		for (let i = 0, len = session.cells.length, cell, div; i < len; i++) {
			cell = session.cells[i];
			div = dom.utils.createElement('DIV');
			div.textContent = text;
			cell.replaceChildren(div);
		}

		// caret after the committed text in the active cell
		const textNode = session.active.firstElementChild?.firstChild;
		if (textNode) $.selection.setRange(textNode, textNode.length, textNode, textNode.length);

		// one history entry for the whole fill — snapshot the live DOM as-is (selection
		// classes included) so a trailing non-composing input sees no content change
		$.history.resume();
		$.history.push(false);

		const root = $.history.getRootStack()[session.rootKey];
		this.#tx = {
			rootKey: session.rootKey,
			beforeIndex: session.beforeIndex,
			beforeContent: session.beforeContent,
			afterIndex: root.index,
			afterContent: root.value[root.index]?.content,
			tablePath: session.tablePath,
			fixedPos: session.fixedPos,
			activePos: session.activePos,
		};
	}

	/**
	 * @description Restores the active cell's original rich content and the original selection.
	 * Produces no undoable change — candidate edits never reached the history stack.
	 */
	#cancel() {
		const session = this.#session;
		this.#session = null;

		session.active.innerHTML = session.activeHTML;
		this.#reselect(session.table, session.fixed, session.active);
		this.#$.history.resume();
	}

	/**
	 * @description Re-establishes the logical multi-cell selection (plugin state + highlight),
	 * keeping the fixed/active direction. Used after cancels and history restores.
	 * @param {HTMLTableElement} table Target table
	 * @param {HTMLTableCellElement} fixed Fixed-end cell
	 * @param {HTMLTableCellElement} active Active-end cell
	 */
	#reselect(table, fixed, active) {
		const main = this.#main;
		main.setState('selectedTable', table);
		main.setState('selectedCell', active);
		main.selectionService.initCellSelection(fixed);
		main.selectionService.setMultiCells(fixed, active);
		main.setState('selectedCells', Array.from(table.querySelectorAll('.' + SELECTED_CELL_CLASS)));
	}

	/**
	 * @description After an undo/redo, if the stack landed on either boundary of the last fill
	 * transaction, re-apply the logical cell selection on the rebuilt nodes.
	 */
	#AfterHistoryNav() {
		if (this.#destroyed) return;
		const tx = this.#tx;
		if (!tx) return;

		const root = this.#$.history.getRootStack()?.[tx.rootKey];
		const item = root?.value[root.index];
		if (!item) return;

		const atBefore = root.index === tx.beforeIndex && item.content === tx.beforeContent;
		const atAfter = root.index === tx.afterIndex && item.content === tx.afterContent;
		if (!atBefore && !atAfter) return;

		const wysiwyg = this.#$.frameRoots.get(tx.rootKey)?.get('wysiwyg');
		if (!wysiwyg) return;

		const table = getNodeFromPath(tx.tablePath, wysiwyg);
		if (!dom.check.isTable(table)) return;

		const fixed = table.rows[tx.fixedPos.row]?.cells[tx.fixedPos.cell];
		const active = table.rows[tx.activePos.row]?.cells[tx.activePos.cell];
		if (!fixed || !active) return;

		this.#reselect(table, fixed, active);
	}
}

export default TableCompositionFillService;
