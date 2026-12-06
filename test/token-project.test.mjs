import test from 'node:test';
import assert from 'node:assert/strict';
import { Buffer } from 'node:buffer';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

import './register-hooks.mjs';

const tp = await import('../core/token-project.ts');
const { deriveColors } = await import('../src/color-derivation.ts');
const State = (await import('../src/state.js')).default;
const { importThemePackage, serializeTokenProject, TOKEN_PROJECT_ENTRY } = await import('../src/systems/token-project-package.ts');
const { UZIP } = await import('../core/vendor/UZIP.js');

// State's asset bootstrap touches a couple of browser globals when a project
// is created; provide minimal Node stand-ins.
globalThis.crypto ??= (await import('node:crypto')).webcrypto;
globalThis.window ??= { crypto: globalThis.crypto };
globalThis.Image ??= class Image {};
globalThis.URL ??= { createObjectURL: () => 'blob:stub', revokeObjectURL: () => {} };
globalThis.alert ??= () => {};
globalThis.requestAnimationFrame ??= (f) => setTimeout(() => f(0), 0);

const { resolveTokenProject, validateTokenProject, parseTokenProject, createRootTokenProject, TokenProjectError, COLOR_ROLES, normalizeHex } = tp;

function toSnake(str) {
	return str.replace(/[A-Z]/g, (letter) => `_${letter.toLowerCase()}`);
}

// A valid root theme needs every Theme.colors role; seed them from the same
// default table the editor migrates, then let callers override.
function seedProject(overrides = {}, rootId = 'base') {
	const colors = deriveColors(
		Object.fromEntries(COLOR_ROLES.map((r) => [r, '#808080ff'])),
		new Set()
	);
	const project = createRootTokenProject(colors, rootId, rootId);
	for(const [token, def] of Object.entries(overrides)) {
		project.themes[rootId].tokens[token] = def;
	}
	return validateOrThrow(project);
}

function validateOrThrow(project) {
	const errors = validateTokenProject(project);
	if(errors.length > 0) throw new TokenProjectError(errors);
	return project;
}

function clone(v) {
	return structuredClone(v);
}

function themeTxtFromColors(colors) {
	const lines = [
		'# FUTO Keyboard Theme Configuration',
		'# Format version: 1.0',
		'name = "Roundtrip Theme"',
		'author = "Tester"',
		'id = "p.test.roundtrip"',
		'version = 1',
		'description = ""',
		'',
		'[options]',
		'auto_borders = true',
		'center_hints = false',
		'roundedness = 1.0',
		'scale_text = 1.0',
		'scale_hints = 1.0',
		'weight_text = 400',
		'weight_hints = 500',
		'',
		'[colors]'
	];
	for(const role of COLOR_ROLES) {
		lines.push(`${toSnake(role)} = "${colors[role]}"`);
	}
	return lines.join('\n') + '\n';
}

// ---------------------------------------------------------------------------
// late-binding
// ---------------------------------------------------------------------------

test('late-binding', async (t) => {
	await t.test('task example: inherited alias re-resolves from the selected theme', () => {
		const project = seedProject({ accent: { value: '#336699' }, primary: { ref: 'accent' } });
		project.themes.dark = { parent: 'base', tokens: { accent: { value: '#112233' } } };
		project.activeTheme = 'dark';
		validateOrThrow(project);

		const dark = resolveTokenProject(project, 'dark');
		assert.equal(dark.values.primary, '#112233');
		assert.equal(dark.values.accent, '#112233');
		assert.equal(dark.origins.primary, 'base');
		assert.equal(dark.origins.accent, 'dark');
		const edge = dark.edges.find((e) => e.from === 'primary');
		assert.deepEqual(edge, { from: 'primary', to: 'accent', definedIn: 'base' });

		const base = resolveTokenProject(project, 'base');
		assert.equal(base.values.primary, '#336699');
		assert.equal(base.origins.primary, 'base');

		// Overriding primary on dark changes only primary; removing the
		// override falls back to the late-bound alias again.
		project.themes.dark.tokens.primary = { value: '#ffffff' };
		assert.equal(resolveTokenProject(project, 'dark').values.primary, '#ffffff');
		assert.equal(resolveTokenProject(project, 'dark').values.accent, '#112233');
		delete project.themes.dark.tokens.primary;
		assert.equal(resolveTokenProject(project, 'dark').values.primary, '#112233');
	});

	await t.test('multi-level inheritance and sibling isolation', () => {
		const project = seedProject({ accent: { value: '#336699' }, primary: { ref: 'accent' } });
		project.themes.mid = { parent: 'base', tokens: { accent: { value: '#aabbcc' } } };
		project.themes.dark = { parent: 'mid', tokens: {} };
		project.themes.sibling = { parent: 'base', tokens: {} };
		validateOrThrow(project);

		const dark = resolveTokenProject(project, 'dark');
		// Alias is defined in base but its target is looked up again from
		// `dark`, whose chain finds mid's accent first.
		assert.equal(dark.values.primary, '#aabbcc');
		assert.equal(dark.origins.primary, 'base');
		assert.equal(dark.origins.accent, 'mid');

		const before = resolveTokenProject(project, 'sibling');
		assert.equal(before.values.primary, '#336699');

		// Change base.accent: dark still follows mid's override, the
		// sibling without an override follows the change.
		project.themes.base.tokens.accent = { value: '#102030' };
		assert.equal(resolveTokenProject(project, 'dark').values.primary, '#aabbcc');
		const siblingAfter = resolveTokenProject(project, 'sibling');
		assert.equal(siblingAfter.values.primary, '#102030');
		assert.equal(siblingAfter.values.accent, '#102030');
	});

	await t.test('edges are sorted and report defining theme', () => {
		const project = seedProject({ zeta: { ref: 'accent' }, alpha: { ref: 'accent' }, accent: { value: '#010203' } });
		const { edges } = resolveTokenProject(project, 'base');
		const froms = edges.map((e) => e.from);
		assert.deepEqual(froms, [...froms].sort());
		const alpha = edges.find((e) => e.from === 'alpha');
		assert.deepEqual(alpha, { from: 'alpha', to: 'accent', definedIn: 'base' });
	});

	await t.test('hex normalization and immutability', () => {
		const project = seedProject({ accent: { value: '#AABBCCDD' } });
		const snapshot = clone(project);
		const resolved = resolveTokenProject(project, 'base');
		assert.equal(resolved.values.accent, '#aabbccdd');
		assert.deepEqual(project, snapshot);

		const normalized = parseTokenProject(clone(project));
		assert.equal(normalized.themes.base.tokens.accent.value, '#aabbccdd');
		assert.notEqual(normalized, project);

		assert.throws(() => seedProject({ bad: { value: 'red' } }), TokenProjectError);
		assert.throws(() => seedProject({ bad: { value: '#123' } }), TokenProjectError);
		assert.throws(() => seedProject({ bad: { value: '#1234567' } }), TokenProjectError);
		assert.equal(normalizeHex('#ABCDEF'), '#abcdef');
		assert.equal(normalizeHex('#abcdef00'), '#abcdef00');
	});

	await t.test('every required role resolves and no alias is permanently expanded', () => {
		const project = seedProject({ primary: { ref: 'accent' }, accent: { value: '#123456' } });
		project.themes.child = { parent: 'base', tokens: { accent: { value: '#654321' } } };
		validateOrThrow(project);

		for(const themeId of ['base', 'child']) {
			const { values } = resolveTokenProject(project, themeId);
			for(const role of COLOR_ROLES) assert.match(values[role], /^#[0-9a-f]{6}([0-9a-f]{2})?$/);
		}
		// The graph still stores the alias, never its expanded color.
		assert.deepEqual(project.themes.base.tokens.primary, { ref: 'accent' });
		assert.equal(resolveTokenProject(project, 'child').values.primary, '#654321');
		assert.equal(resolveTokenProject(project, 'base').values.primary, '#123456');
	});
});

// ---------------------------------------------------------------------------
// cycles-history
// ---------------------------------------------------------------------------

test('cycles-history', async (t) => {
	await t.test('parent chain problems name the theme path', () => {
		const project = seedProject();
		project.themes.a = { parent: 'b', tokens: {} };
		project.themes.b = { parent: 'a', tokens: {} };
		const errors = validateTokenProject(project);
		assert.ok(errors.some((d) => d.code === 'parent-cycle' && d.theme === 'a' && d.path.includes('a') && d.path.includes('b')));

		const orphan = seedProject();
		orphan.themes.x = { parent: 'ghost', tokens: {} };
		const orphanErrors = validateTokenProject(orphan);
		assert.ok(orphanErrors.some((d) => d.code === 'missing-parent' && d.theme === 'x'));
	});

	await t.test('missing references name theme and token', () => {
		const project = seedProject();
		project.themes.base.tokens.primary = { ref: 'doesNotExist' };
		const errors = validateTokenProject(project);
		const hit = errors.find((d) => d.code === 'missing-ref');
		assert.ok(hit);
		assert.equal(hit.theme, 'base');
		assert.equal(hit.token, 'primary');
		assert.ok(hit.message.includes('doesNotExist'));
	});

	await t.test('a cycle appearing only in a child blocks the whole graph', () => {
		// base alone is healthy: primary -> accent -> literal.
		const project = seedProject({ accent: { value: '#112233' }, primary: { ref: 'accent' } });
		assert.deepEqual(validateTokenProject(project), []);

		project.themes.child = { parent: 'base', tokens: { accent: { ref: 'primary' } } };
		const errors = validateTokenProject(project);
		const cycle = errors.find((d) => d.code === 'ref-cycle');
		assert.ok(cycle, 'child-only alias cycle must be reported');
		assert.equal(cycle.theme, 'child');
		assert.ok(cycle.path.join(' -> ').includes('child.primary') || cycle.message.includes('primary'));
		// Base still resolves on its own.
		assert.equal(resolveTokenProject(project, 'base').values.primary, '#112233');
		assert.throws(() => resolveTokenProject(project, 'child'), TokenProjectError);
	});

	await t.test('failed edits create no undo command and leave graph and previews intact', () => {
		State.newProject('cycles-test');
		const root = State.activeThemeId;
		const commandsBefore = State.commands.length;
		const graphBefore = clone(State.tokenProject);
		const flatBefore = {...State.theme.colors};

		const badRef = State.setTokenRef(root, 'primary', 'missingToken');
		assert.equal(badRef.ok, false);
		assert.ok(badRef.errors[0].message.includes('missingToken'));
		assert.equal(State.commands.length, commandsBefore);
		assert.deepEqual(State.tokenProject, graphBefore);
		assert.deepEqual(State.theme.colors, flatBefore);
		assert.equal(State.tokenDiagnostics.length > 0, true);

		// Child-only cycle attempted through the real edit API.  Build the
		// healthy base first (primary -> accent -> literal), then the child
		// override accent -> primary is the edit that closes the loop.
		State.setTokenValue(root, 'accent', '#112233');
		State.setTokenRef(root, 'primary', 'accent');
		const added = State.addTheme('cycleChild', root);
		assert.equal(added.ok, true);
		const blocked = State.setTokenRef('cycleChild', 'accent', 'primary');
		assert.equal(blocked.ok, false);
		assert.equal(blocked.errors[0].code, 'ref-cycle');
		// The failed cycle edit pushed nothing onto the command stack.
		const stackTop = State.commands[State.commands.length - 1].name;
		assert.notEqual(stackTop, 'Set alias accent -> primary');
		// Active theme still resolves; previews were never torn down.
		assert.equal(typeof State.theme.colors.primary, 'string');
	});

	await t.test('successful edits undo back to the old graph and redo forward', () => {
		State.newProject('history-test');
		const root = State.activeThemeId;
		const original = resolveTokenProject(State.tokenProject, root).values.primary;

		const edit = State.setTokenValue(root, 'primary', '#a1b2c3');
		assert.equal(edit.ok, true);
		assert.equal(State.theme.colors.primary, '#a1b2c3');
		assert.equal(resolveTokenProject(State.tokenProject, root).values.primary, '#a1b2c3');

		State.undo();
		assert.equal(State.theme.colors.primary, original);
		assert.equal(resolveTokenProject(State.tokenProject, root).values.primary, original);

		State.redo();
		assert.equal(State.theme.colors.primary, '#a1b2c3');
		assert.deepEqual(State.tokenProject.themes[root].tokens.primary, { value: '#a1b2c3' });

		// Clearing an override is its own undoable edit.
		State.addTheme('kid', root);
		State.setTokenValue('kid', 'primary', '#ffffff');
		assert.equal(resolveTokenProject(State.tokenProject, 'kid').values.primary, '#ffffff');
		State.clearTokenOverride('kid', 'primary');
		assert.equal('primary' in State.tokenProject.themes.kid.tokens, false);
		State.undo();
		assert.deepEqual(State.tokenProject.themes.kid.tokens.primary, { value: '#ffffff' });
	});

	await t.test('new root theme is seeded with every role; new child inherits', () => {
		State.newProject('root-seed-test');
		const root = State.activeThemeId;
		const activeValues = resolveTokenProject(State.tokenProject, root).values;

		const child = State.addTheme('child', root);
		assert.equal(child.ok, true);
		assert.deepEqual(State.tokenProject.themes.child.tokens, {});
		assert.equal(resolveTokenProject(State.tokenProject, 'child').values.primary, activeValues.primary);

		const newRoot = State.addTheme('secondRoot', null);
		assert.equal(newRoot.ok, true);
		for(const role of COLOR_ROLES) {
			assert.deepEqual(State.tokenProject.themes.secondRoot.tokens[role], { value: activeValues[role] });
		}
		// Whole graph (both roots) still validates.
		assert.deepEqual(validateTokenProject(State.tokenProject), []);
	});
});

// ---------------------------------------------------------------------------
// zip-roundtrip
// ---------------------------------------------------------------------------

test('zip-roundtrip', async (t) => {
	await t.test('graph zip matches flat theme.txt and re-imports as graph', () => {
		const project = seedProject({ accent: { value: '#336699' }, primary: { ref: 'accent' } });
		project.themes.dark = { parent: 'base', tokens: { accent: { value: '#112233' } } };
		project.activeTheme = 'dark';
		validateOrThrow(project);

		const flat = resolveTokenProject(project, 'dark').values;
		const zip = UZIP.encode({
			'theme.txt': new TextEncoder().encode(themeTxtFromColors(flat)),
			[TOKEN_PROJECT_ENTRY]: serializeTokenProject(project)
		});

		const imported = importThemePackage(zip, false);
		assert.notEqual(imported.tokenProject, undefined);
		assert.deepEqual(imported.tokenProject, project);
		for(const role of COLOR_ROLES) {
			assert.equal(imported.newTheme.colors[role], flat[role]);
		}
	});

	await t.test('mismatch between graph and theme.txt rejects the package', () => {
		const project = seedProject();
		const flat = resolveTokenProject(project, 'base').values;
		flat.primary = '#ffffff'; // deliberately out of sync
		const zip = UZIP.encode({
			'theme.txt': new TextEncoder().encode(themeTxtFromColors(flat)),
			[TOKEN_PROJECT_ENTRY]: serializeTokenProject(project)
		});
		assert.throws(() => importThemePackage(zip, false), (e) => e.code === undefined && e.diagnostics[0].code === 'zip-mismatch');
	});

	await t.test('legacy package without graph keeps importToml path and migrates to a root theme', () => {
		const legacyColors = deriveColors(
			Object.fromEntries(COLOR_ROLES.map((r) => [r, '#707070'])),
			new Set()
		);
		const zip = UZIP.encode({
			'theme.txt': new TextEncoder().encode(themeTxtFromColors(legacyColors))
		});

		const imported = importThemePackage(zip, false);
		assert.equal(imported.tokenProject, undefined);
		assert.equal(imported.newTheme.colors.primary, legacyColors.primary);

		State.newProject('legacy-zip', () => {
			State.theme = imported.newTheme;
		});
		assert.equal(State.activeThemeId, 'root');
		const rootTokens = State.tokenProject.themes.root.tokens;
		for(const role of COLOR_ROLES) {
			assert.deepEqual(rootTokens[role], { value: legacyColors[role] });
		}
		// No ref strings leak into the flat table the keyboard reads.
		for(const role of COLOR_ROLES) assert.match(State.theme.colors[role], /^#[0-9a-f]{6}([0-9a-f]{2})?$/);
	});

	await t.test('export -> import -> edit base accent moves only non-overriding variants', () => {
		const project = seedProject({ accent: { value: '#336699' }, primary: { ref: 'accent' } });
		project.themes.dark = { parent: 'base', tokens: { accent: { value: '#112233' } } };
		project.themes.light = { parent: 'base', tokens: {} };
		project.activeTheme = 'light';
		validateOrThrow(project);

		function roundTrip(graph) {
			const flat = resolveTokenProject(graph, graph.activeTheme).values;
			const zip = UZIP.encode({
				'theme.txt': new TextEncoder().encode(themeTxtFromColors(flat)),
				[TOKEN_PROJECT_ENTRY]: serializeTokenProject(graph)
			});
			return importThemePackage(zip, false).tokenProject;
		}

		const reImported = roundTrip(project);
		assert.equal(resolveTokenProject(reImported, 'light').values.primary, '#336699');
		assert.equal(resolveTokenProject(reImported, 'dark').values.primary, '#112233');

		reImported.themes.base.tokens.accent = { value: '#aabbcc' };
		validateOrThrow(reImported);
		assert.equal(resolveTokenProject(reImported, 'light').values.primary, '#aabbcc');
		assert.equal(resolveTokenProject(reImported, 'dark').values.primary, '#112233');

		// theme.txt produced for export must never contain ref strings.
		const flat = resolveTokenProject(reImported, 'dark').values;
		const txt = themeTxtFromColors(flat);
		const colorSection = txt.split('[colors]')[1];
		for(const line of colorSection.split('\n')) {
			if(line.trim()) assert.match(line, /^[a-z_]+ = "#[0-9a-f]{6}([0-9a-f]{2})?"$/);
		}
	});
});

// ---------------------------------------------------------------------------
// live-preview (real Chrome via task_support/browser.mjs)
// ---------------------------------------------------------------------------

test('live-preview', async () => {
	const { browser } = await import('../task_support/browser.mjs');
	const b = await browser();
	const downloadDir = await mkdtemp(join(tmpdir(), 'token-live-'));
	try {
		await b.open(new URL('../www/index.html', import.meta.url).href);
		await b.evaluate('document.readyState');

		// Close the About window and start a blank project.
		await b.evaluate(`(() => {
			const close = document.querySelector('#windowRoot .win .bar button');
			if(close) close.click();
			State.newProject('live-test');
			State.theme.name = 'Live Theme';
			State.theme.author = 'Tester';
			State.theme.id = 'p.test.live';
		})()`);

		// Operate the actual Colors panel: add a dark child of root.
		await b.evaluate(`(() => {
			document.querySelector('#tpNewThemeId').value = 'dark';
			document.querySelector('#tpNewThemeParent').value = State.tokenProject.activeTheme;
			const buttons = [...document.querySelectorAll('#tpToolbar button')];
			buttons.find((x) => x.textContent.trim() === 'Add theme').click();
		})()`);

		const afterAdd = await b.evaluate(`({
			active: State.activeThemeId,
			themes: Object.keys(State.tokenProject.themes),
			parent: State.tokenProject.themes.dark.parent,
			rowCount: document.querySelectorAll('#tpTokenRows .tp-row').length
		})`);
		assert.equal(afterAdd.active, 'dark');
		assert.deepEqual(afterAdd.themes.sort(), ['dark', 'root']);
		assert.equal(afterAdd.parent, 'root');
		assert.ok(afterAdd.rowCount >= COLOR_ROLES.length);

		// Give keyboardSurface a literal override through the row controls.
		await b.evaluate(`(() => {
			const row = document.querySelector('.tp-row[data-token="keyboardSurface"]');
			row.querySelector('.tp-mode').value = 'literal';
			row.querySelector('.tp-mode').dispatchEvent(new Event('change', {bubbles: true}));
		})()`);
		await b.evaluate(`(() => {
			const row = document.querySelector('.tp-row[data-token="keyboardSurface"]');
			row.querySelector('.tp-hex').value = '#112233';
			row.querySelector('.tp-hex').dispatchEvent(new Event('change', {bubbles: true}));
		})()`);

		const rowState = await b.evaluate(`(() => {
			const row = document.querySelector('.tp-row[data-token="keyboardSurface"]');
			return {
				mode: row.querySelector('.tp-mode').value,
				origin: row.querySelector('.tp-origin').textContent.trim(),
				swatch: row.querySelector('.color-input').getAttribute('value'),
				flat: State.theme.colors.keyboardSurface,
				graph: State.tokenProject.themes.dark.tokens.keyboardSurface
			};
		})()`);
		assert.equal(rowState.mode, 'literal');
		assert.equal(rowState.origin, 'local override');
		assert.equal(rowState.swatch, '#112233');
		assert.equal(rowState.flat, '#112233');
		assert.deepEqual(rowState.graph, { value: '#112233' });

		// Both previews must render from the same resolved table.  Switching
		// tabs through the real tab bar triggers the canvas redraw, exactly
		// like a user inspecting both previews.
		const rendered = await b.evaluate(`(() => {
			const switcher = document.querySelector('#wcTabSwitcher');
			const clickTab = (label) => [...switcher.children]
				.find((btn) => btn.textContent.includes(label)).click();
			const contains = (data, rgb) => {
				for(let i = 0; i < data.length; i += 4) {
					if(data[i] === rgb[0] && data[i+1] === rgb[1] && data[i+2] === rgb[2]) return true;
				}
				return false;
			};

			clickTab('Color Preview');
			const material = WorkCanvas.tabs.find((t) => t.tab === 'material').off;
			const mdata = material.getContext('2d').getImageData(0, 0, material.width, material.height).data;
			const bgRgb = State.theme.colors.background.match(/[0-9a-f]{2}/g).map((h) => parseInt(h, 16)).slice(0, 3);

			clickTab('QWERTY');
			const keyboard = WorkCanvas.tabs.find((t) => t.tab === 'keyboard' && t.name === 'QWERTY').off;
			const kdata = keyboard.getContext('2d').getImageData(0, 0, keyboard.width, keyboard.height).data;

			return {
				keyboardHasOverride: contains(kdata, [0x11, 0x22, 0x33]),
				materialBackground: State.theme.colors.background,
				materialHasBackground: contains(mdata, bgRgb),
				visibleCanvas: document.querySelectorAll('canvas').length
			};
		})()`);
		assert.equal(rendered.keyboardHasOverride, true);
		assert.equal(rendered.materialHasBackground, true);
		assert.ok(rendered.visibleCanvas >= 1);

		// Clear the override via the panel button: inheritance returns.
		const inheritedColor = await b.evaluate(`(() => {
			const before = State.theme.colors.keyboardSurface;
			document.querySelector('.tp-row[data-token="keyboardSurface"] .tp-clear').click();
			return { before, after: State.theme.colors.keyboardSurface, mode: document.querySelector('.tp-row[data-token="keyboardSurface"] .tp-mode').value };
		})()`);
		assert.notEqual(inheritedColor.before, inheritedColor.after);
		assert.equal(inheritedColor.mode, 'inherited');
		assert.equal('keyboardSurface' in State.tokenProject.themes.dark.tokens, false);

		// Re-add the override, then exercise real undo/redo shortcuts.
		await b.evaluate(`(() => {
			const row = document.querySelector('.tp-row[data-token="keyboardSurface"]');
			row.querySelector('.tp-mode').value = 'literal';
			row.querySelector('.tp-mode').dispatchEvent(new Event('change', {bubbles: true}));
			row.querySelector('.tp-hex').value = '#112233';
			row.querySelector('.tp-hex').dispatchEvent(new Event('change', {bubbles: true}));
			document.activeElement && document.activeElement.blur && document.activeElement.blur();
		})()`);
		const undoRedo = await b.evaluate(`(() => {
			const kb = WorkCanvas.tabs.find((t) => t.tab === 'keyboard' && t.name === 'QWERTY');
			const sample = () => kb.off.getContext('2d')
				.getImageData(0, 0, kb.off.width, kb.off.height).data;
			const contains = (data, rgb) => {
				for(let i = 0; i < data.length; i += 4) {
					if(data[i] === rgb[0] && data[i+1] === rgb[1] && data[i+2] === rgb[2]) return true;
				}
				return false;
			};
			window.dispatchEvent(new KeyboardEvent('keydown', {key: 'z', ctrlKey: true, bubbles: true}));
			const afterUndo = {
				flat: State.theme.colors.keyboardSurface,
				canvas: contains(sample(), [0x11, 0x22, 0x33])
			};
			window.dispatchEvent(new KeyboardEvent('keydown', {key: 'y', ctrlKey: true, bubbles: true}));
			const afterRedo = {
				flat: State.theme.colors.keyboardSurface,
				canvas: contains(sample(), [0x11, 0x22, 0x33])
			};
			return {afterUndo, afterRedo};
		})()`);
		assert.notEqual(undoRedo.afterUndo.flat, '#112233');
		assert.equal(undoRedo.afterUndo.canvas, false);
		assert.equal(undoRedo.afterRedo.flat, '#112233');
		assert.equal(undoRedo.afterRedo.canvas, true);

		// Real export path: capture the zip blob the Export window builds.
		const exportPayload = await b.evaluate(`(async () => {
			let captured;
			const oldCreate = URL.createObjectURL;
			URL.createObjectURL = (blob) => { captured = blob; return 'blob:captured'; };
			try {
				const fileButtons = [...document.querySelectorAll('#menuBar button')];
				fileButtons.find((x) => x.textContent.includes('File')).click();
				const exportItem = [...document.querySelectorAll('#menuBar .popup button')]
					.find((x) => x.textContent.includes('Export theme'));
				exportItem.click();
				exportItem.click();
				// The first click may only arm "force export" past contrast
				// warnings; keep clicking until a blob appears or the window
				// closes after a clean export.
				for(let clicks = 0; clicks < 3 && !captured; clicks++) {
					const exportButtons = [...document.querySelectorAll('#windowRoot .win button')]
						.filter((x) => x.textContent.trim() === 'Export');
					if(exportButtons.length === 0) break;
					exportButtons[exportButtons.length - 1].click();
					await new Promise((r) => setTimeout(r, 25));
				}
				for(let i = 0; i < 100 && !captured; i++) await new Promise((r) => setTimeout(r, 25));
				if(!captured) throw new Error('export did not produce a blob');
				const bytes = new Uint8Array(await captured.arrayBuffer());
				let binary = '';
				for(const v of bytes) binary += String.fromCharCode(v);
				return btoa(binary);
			} finally {
				URL.createObjectURL = oldCreate;
			}
		})()`);

		const decoded = Buffer.from(exportPayload, 'base64');
		const zipBuffer = decoded.buffer.slice(decoded.byteOffset, decoded.byteOffset + decoded.byteLength);
		const zipBytes = UZIP.parse(zipBuffer);
		assert.ok(zipBytes['theme.txt']);
		assert.ok(zipBytes[TOKEN_PROJECT_ENTRY]);
		const themeTxt = new TextDecoder().decode(zipBytes['theme.txt']);
		const graphJson = JSON.parse(new TextDecoder().decode(zipBytes[TOKEN_PROJECT_ENTRY]));

		assert.ok(themeTxt.includes('keyboard_surface = "#112233"'));
		assert.equal(graphJson.activeTheme, 'dark');
		assert.deepEqual(graphJson.themes.dark.tokens.keyboardSurface, { value: '#112233' });
		// Flat export carries colors only, never refs.
		for(const line of themeTxt.split('\n')) {
			const m = line.match(/^[a-z_]+ = (".*?")/);
			if(m) assert.match(m[1], /^"#[0-9a-f]{6}([0-9a-f]{2})?"$/);
		}

		// Re-importing the captured zip keeps the graph as editing source.
		const roundTrip = await b.evaluate(`async () => {
			const bytes = Uint8Array.from(atob(${JSON.stringify(exportPayload)}), (c) => c.charCodeAt(0));
			const imported = TokenProjectPackage.importThemePackage(bytes.buffer, false);
			return {
				hasGraph: imported.tokenProject !== undefined,
				primary: imported.newTheme.colors.primary,
				darkSurface: imported.tokenProject.themes.dark.tokens.keyboardSurface.value
			};
		}`);
		assert.equal(roundTrip.hasGraph, true);
		assert.equal(roundTrip.darkSurface, '#112233');

		// Invalid edit through the panel shows a diagnostic and keeps the
		// canvas/undo stack untouched.
		const diag = await b.evaluate(`(() => {
			const row0 = document.querySelector('.tp-row[data-token="primary"]');
			row0.querySelector('.tp-mode').value = 'ref';
			row0.querySelector('.tp-mode').dispatchEvent(new Event('change', {bubbles: true}));
			// Count only after the valid mode-switch edit has landed.
			const commands = State.commands.length;
			const row = document.querySelector('.tp-row[data-token="primary"]');
			const refInput = row.querySelector('.tp-ref');
			refInput.value = 'noSuchToken';
			refInput.dispatchEvent(new Event('change', {bubbles: true}));
			return {
				commandsBefore: commands,
				commandsAfter: State.commands.length,
				message: document.querySelector('#tpDiagnostics').textContent,
				shown: document.querySelector('#tpDiagnostics').style.display !== 'none',
				primaryStillColor: /^#[0-9a-f]{6}([0-9a-f]{2})?$/.test(State.theme.colors.primary)
			};
		})()`);
		assert.equal(diag.shown, true);
		assert.ok(diag.message.includes('noSuchToken'));
		assert.equal(diag.primaryStillColor, true);
		assert.equal(diag.commandsAfter, diag.commandsBefore);

		void downloadDir;
	} finally {
		await b.close();
		await rm(downloadDir, { recursive: true, force: true });
	}
});
