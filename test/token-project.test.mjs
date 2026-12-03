import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync, writeFileSync, mkdtempSync, readdirSync, rmSync, existsSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join, dirname} from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';
import {parse as parseToml} from 'smol-toml';

import {
	resolveTokenProject,
	validateTokenProject,
	assertValidTokenProject,
	normalizeTokenProject,
	parseTokenProjectJson,
	encodeTokenProjectJson,
	createRootTokenProject,
	reconcileGraphWithFlatColors,
	TokenProjectError,
	COLOR_HEX_RE,
} from '../core/token-project.ts';
import {DEFAULT_THEME} from '../core/keyboard/types/Theme.ts';
import {UZIP} from '../core/vendor/UZIP.js';
import {browser} from '../task_support/browser.mjs';

const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = join(here, '..');
const wwwIndex = pathToFileURL(join(repoRoot, 'www', 'index.html')).href;

// The cycles-history and zip-roundtrip groups exercise the REAL bundled
// State/bridge/TOML modules (JSX + extensionless imports cannot be loaded by
// plain Node). The helper bundle is built by task_support/build.mjs before the
// test runner starts (see task_support/run-target.mjs). The bundled idb module
// touches IndexedDB globals at import time, so install minimal stubs first.
function installNodeStubs() {
	for(const name of ['IDBRequest', 'IDBTransaction', 'IDBDatabase', 'IDBObjectStore', 'IDBIndex', 'IDBCursor', 'IDBCursorWithValue', 'IDBKeyRange', 'IDBVersionChangeEvent']) {
		if(!globalThis[name]) globalThis[name] = class {};
	}
	if(!globalThis.indexedDB) {
		globalThis.indexedDB = {
			open() {
				const req = new globalThis.IDBRequest();
				req.addEventListener = () => {};
				return req;
			},
			deleteDatabase() {
				const req = new globalThis.IDBRequest();
				req.addEventListener = () => {};
				return req;
			},
		};
	}
	// The helper bundle includes the full editor module graph (makeToml lives
	// in ExportWindow.jsx, which imports the UI and keyboard renderer). A few
	// modules touch document at evaluation time; provide a permissive stub for
	// the Node-only groups. The live-preview group drives real Chrome.
	const anyElement = () => new Proxy({
		style: {},
		classList: {add() {}, remove() {}, toggle() {}},
		addEventListener() {}, removeEventListener() {},
		appendChild() {}, removeChild() {}, replaceChildren() {},
		setAttribute() {}, removeAttribute() {},
		querySelector() {return null;}, querySelectorAll() {return [];},
	}, {
		get(target, prop) {
			if(prop in target) return target[prop];
			return () => anyElement();
		},
		set() { return true; },
	});
	if(!globalThis.document) {
		globalThis.document = {
			createElement: () => anyElement(),
			createTextNode: () => anyElement(),
			createDocumentFragment: () => anyElement(),
			head: anyElement(), body: anyElement(), documentElement: anyElement(),
			addEventListener() {}, removeEventListener() {},
			querySelector() {return null;}, querySelectorAll() {return [];},
		};
	}
	if(!globalThis.window) globalThis.window = globalThis;
	if(!globalThis.navigator) globalThis.navigator = {userAgent: 'node-test'};
}
installNodeStubs();
const helpers = await import(pathToFileURL(join(here, '.build', 'token-helpers.mjs')).href);

const ROLE_KEYS = Object.keys(DEFAULT_THEME.colors);

function fullRoleColors(seed = 0) {
	const colors = {};
	ROLE_KEYS.forEach((k, i) => {
		const r = (i * 47 + seed * 13 + 16) % 256;
		const g = (i * 83 + seed * 29 + 32) % 256;
		const b = (i * 131 + seed * 7 + 48) % 256;
		colors[k] = '#' + [r, g, b].map((v) => v.toString(16).padStart(2, '0')).join('');
	});
	return colors;
}

function fullRoleGraph(overrides = {}) {
	const graph = createRootTokenProject(fullRoleColors(1), 'base');
	for(const [themeId, spec] of Object.entries(overrides.themes ?? {})) {
		graph.themes[themeId] = {parent: spec.parent ?? null, tokens: spec.tokens ?? {}};
	}
	if(overrides.activeTheme) graph.activeTheme = overrides.activeTheme;
	return graph;
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function waitUntil(label, fn, {timeout = 25000, interval = 120} = {}) {
	const deadline = Date.now() + timeout;
	let lastError;
	while(Date.now() < deadline) {
		try {
			const value = await fn();
			if(value) return value;
		} catch(e) { lastError = e; }
		await sleep(interval);
	}
	throw new Error(`timed out waiting for ${label}` + (lastError ? `: ${lastError.message}` : ''));
}

// ---------------------------------------------------------------------------
// Group 1: late-binding resolution, multi-level inheritance, sibling isolation,
// local override and delete-to-fallback.
// ---------------------------------------------------------------------------
test('late-binding', async (t) => {
	await t.test('spec example: inherited ref is late-bound from the selected theme', () => {
		const project = {
			format: 1, activeTheme: 'dark',
			themes: {
				base: {parent: null, tokens: {accent: {value: '#336699'}, primary: {ref: 'accent'}}},
				dark: {parent: 'base', tokens: {accent: {value: '#112233'}}},
			},
		};
		const snapshot = JSON.stringify(project);
		const dark = resolveTokenProject(project, 'dark');
		assert.equal(dark.values.primary, '#112233', 'dark.primary must resolve through dark.accent override');
		assert.equal(dark.values.accent, '#112233');
		assert.equal(dark.origins.primary, 'base', 'primary definition lives in base');
		assert.equal(dark.origins.accent, 'dark');
		assert.deepEqual(dark.edges, [{from: 'primary', to: 'accent', definedIn: 'base'}]);
		const base = resolveTokenProject(project, 'base');
		assert.equal(base.values.primary, '#336699', 'base alias expands against base itself');
		assert.equal(JSON.stringify(project), snapshot, 'resolve must not mutate the graph');
	});

	await t.test('multi-level chains keep late binding through inherited aliases', () => {
		const project = {
			format: 1, activeTheme: 'child',
			themes: {
				root: {parent: null, tokens: {a: {value: '#000000'}, b: {ref: 'a'}, shared: {value: '#101010'}}},
				mid: {parent: 'root', tokens: {a: {value: '#222222'}, c: {ref: 'b'}}},
				child: {parent: 'mid', tokens: {}},
				sib: {parent: 'mid', tokens: {a: {value: '#333333'}}},
			},
		};
		const child = resolveTokenProject(project, 'child');
		assert.equal(child.values.a, '#222222', 'nearest definition wins');
		assert.equal(child.values.b, '#222222', 'root.b ref a is re-looked-up from child -> mid.a');
		assert.equal(child.values.c, '#222222', 'chain of refs stays late-bound');
		assert.equal(child.origins.b, 'root');
		assert.equal(child.origins.c, 'mid');

		const sib = resolveTokenProject(project, 'sib');
		assert.equal(sib.values.a, '#333333');
		assert.equal(sib.values.b, '#333333', 'sibling override retargets the inherited alias');
		const root = resolveTokenProject(project, 'root');
		assert.equal(root.values.b, '#000000', 'root evaluation is unaffected by descendants');
	});

	await t.test('sibling isolation: base change reaches only non-overriding branches', () => {
		const project = {
			format: 1, activeTheme: 'dark',
			themes: {
				base: {parent: null, tokens: {accent: {value: '#336699'}, primary: {ref: 'accent'}}},
				dark: {parent: 'base', tokens: {accent: {value: '#112233'}}},
				light: {parent: 'base', tokens: {}},
			},
		};
		project.themes.base.tokens.accent.value = '#aabbcc';
		assert.equal(resolveTokenProject(project, 'dark').values.accent, '#112233', 'dark keeps its accent override');
		assert.equal(resolveTokenProject(project, 'dark').values.primary, '#112233');
		assert.equal(resolveTokenProject(project, 'light').values.primary, '#aabbcc', 'override-free sibling sees new base');
		assert.equal(resolveTokenProject(project, 'base').values.primary, '#aabbcc');
	});

	await t.test('local override then delete restores inherited value', () => {
		const project = {
			format: 1, activeTheme: 'dark',
			themes: {
				base: {parent: null, tokens: {accent: {value: '#336699'}, primary: {ref: 'accent'}}},
				dark: {parent: 'base', tokens: {accent: {value: '#112233'}}},
			},
		};
		project.themes.dark.tokens.primary = {value: '#ffffff'};
		let r = resolveTokenProject(project, 'dark');
		assert.equal(r.values.primary, '#ffffff');
		assert.equal(r.origins.primary, 'dark');
		delete project.themes.dark.tokens.primary;
		r = resolveTokenProject(project, 'dark');
		assert.equal(r.values.primary, '#112233', 'deleting the override falls back to base alias');
		assert.equal(r.origins.primary, 'base');
	});

	await t.test('colors normalize to lowercase and 8-digit hex is accepted; edges sort by from', () => {
		const project = {
			format: 1, activeTheme: 'a',
			themes: {
				a: {parent: null, tokens: {
					zeta: {value: '#AABBCCDD'},
					alpha: {ref: 'zeta'},
					mid: {value: '#123456'},
					beta: {ref: 'mid'},
				}},
			},
		};
		const r = resolveTokenProject(project, 'a');
		assert.equal(r.values.zeta, '#aabbccdd');
		assert.equal(r.values.alpha, '#aabbccdd');
		assert.deepEqual(r.edges.map((e) => e.from), ['alpha', 'beta']);
		assert.ok(COLOR_HEX_RE.test('#00000000') && COLOR_HEX_RE.test('#ABCDEF'));
	});

	await t.test('extra semantic tokens are allowed alongside all roles', () => {
		const graph = fullRoleGraph();
		graph.themes.base.tokens.extraSemantic = {value: '#010203'};
		graph.themes.base.tokens.linkColor = {ref: 'extraSemantic'};
		const r = resolveTokenProject(graph, 'base');
		assert.equal(r.values.extraSemantic, '#010203');
		assert.equal(r.values.linkColor, '#010203');
		for(const k of ROLE_KEYS) assert.ok(COLOR_HEX_RE.test(r.values[k]), `role ${k} resolves`);
	});
});

// ---------------------------------------------------------------------------
// Group 2: whole-graph validation, child-only cycles and the history guard.
// ---------------------------------------------------------------------------
test('cycles-history', async (t) => {
	await t.test('child-only ref cycle is reported with theme and token path', () => {
		const cycle = {
			format: 1, activeTheme: 'base', // even when the bad child is not active
			themes: {
				base: {parent: null, tokens: {primary: {ref: 'accent'}, accent: {value: '#123456'}}},
				child: {parent: 'base', tokens: {accent: {ref: 'primary'}}},
			},
		};
		const issues = validateTokenProject(cycle);
		const cycleIssues = issues.filter((i) => i.code === 'ref-cycle');
		assert.ok(cycleIssues.length >= 1, 'expected a ref-cycle diagnostic');
		const text = cycleIssues.map((i) => i.message).join('\n');
		assert.match(text, /child/);
		assert.match(text, /accent/);
		assert.match(text, /primary/);
		// Validation checks every theme: the child cycle blocks commit while
		// base alone resolves fine.
		assert.equal(resolveTokenProject(cycle, 'base').values.primary, '#123456');
		assert.throws(() => resolveTokenProject(cycle, 'child'), TokenProjectError);
		try {
			assertValidTokenProject(cycle);
			assert.fail('assertValidTokenProject must reject the graph');
		} catch(e) {
			assert.ok(e instanceof TokenProjectError);
			assert.ok(e.issues.some((i) => i.code === 'ref-cycle'));
		}
	});

	await t.test('missing parent, parent cycle, bad color and missing ref all name paths', () => {
		const missingParent = {format: 1, activeTheme: 'a', themes: {a: {parent: 'ghost', tokens: {x: {value: '#fff'}}}}};
		assert.ok(validateTokenProject(missingParent).some((i) => i.code === 'missing-parent' && /ghost/.test(i.message) && /"a"/.test(i.message)));

		const parentCycle = {format: 1, activeTheme: 'a', themes: {a: {parent: 'b', tokens: {}}, b: {parent: 'a', tokens: {}}}};
		assert.ok(validateTokenProject(parentCycle).some((i) => i.code === 'parent-cycle' && /a -> b -> a|b -> a -> b/.test(i.message)));

		const badColor = {format: 1, activeTheme: 'a', themes: {a: {parent: null, tokens: {x: {value: '#zzzzzz'}}}}};
		assert.ok(validateTokenProject(badColor).some((i) => i.code === 'bad-color' && /a/.test(i.message) && /x/.test(i.message)));

		const both = {format: 1, activeTheme: 'a', themes: {a: {parent: null, tokens: {x: {value: '#ffffff', ref: 'y'}}}}};
		assert.ok(validateTokenProject(both).some((i) => i.code === 'bad-definition'));

		const neither = {format: 1, activeTheme: 'a', themes: {a: {parent: null, tokens: {x: {}}}}};
		assert.ok(validateTokenProject(neither).some((i) => i.code === 'bad-definition'));

		const missingRef = {format: 1, activeTheme: 'a', themes: {a: {parent: null, tokens: {x: {ref: 'nope'}}}}};
		assert.ok(validateTokenProject(missingRef).some((i) => i.code === 'missing-ref' && /nope/.test(i.message)));

		const emptyId = {format: 1, activeTheme: '', themes: {'': {parent: null, tokens: {}}}};
		assert.ok(validateTokenProject(emptyId).some((i) => ['bad-active-theme', 'bad-theme-id'].includes(i.code)));
	});

	await t.test('failed edit through the real bridge pushes no undo command and keeps the graph', () => {
		const {State, TokenGraphBridge: TG} = helpers;
		State.isProjectLoaded = true;
		State.commands = [];
		State.redoableCommands = [];
		State.tokenProject = fullRoleGraph();
		State.tokenResolution = null;
		State.theme = structuredClone(DEFAULT_THEME);

		const before = JSON.stringify(State.tokenProject);
		const beforePrimary = State.tokenProject.themes.base.tokens.primary.value;

		// Invalid ref target: validation fails before State.execute.
		const badRef = TG.applyTokenRef('base', 'primary', 'does-not-exist');
		assert.equal(badRef.ok, false);
		assert.ok(/does-not-exist|reference|token/i.test(badRef.error ?? ''));
		assert.equal(State.commands.length, 0, 'no history command for a rejected edit');
		assert.equal(JSON.stringify(State.tokenProject), before, 'graph untouched');

		// Child-only cycle assembled as a candidate and sent through the same
		// commit gate the color panel uses.
		const cycleCandidate = structuredClone(State.tokenProject);
		cycleCandidate.themes.base.tokens.accent = {value: '#123456'};
		cycleCandidate.themes.base.tokens.primary = {ref: 'accent'};
		cycleCandidate.themes.child = {parent: 'base', tokens: {accent: {ref: 'primary'}}};
		cycleCandidate.activeTheme = 'child';
		const cycleResult = TG.commitCandidate('attempt child cycle', cycleCandidate);
		assert.equal(cycleResult.ok, false);
		assert.match(cycleResult.error ?? '', /cycle/i);
		assert.equal(State.commands.length, 0, 'cycle rejection creates no undo command');
		assert.equal(State.tokenProject.activeTheme, 'base');
		assert.equal(State.tokenProject.themes.base.tokens.primary.value, beforePrimary);

		// A malformed literal is rejected at the helper layer too.
		const badHex = TG.applyTokenLiteral('base', 'primary', 'not-a-color');
		assert.equal(badHex.ok, false);
		assert.equal(State.commands.length, 0);
	});

	await t.test('successful graph edit is undoable/redoable through the real State stack', () => {
		const {State, TokenGraphBridge: TG} = helpers;
		State.isProjectLoaded = true;
		State.commands = [];
		State.redoableCommands = [];
		State.tokenProject = fullRoleGraph(7);
		State.tokenResolution = null;
		State.theme = structuredClone(DEFAULT_THEME);

		const original = State.tokenProject.themes.base.tokens.primary.value;
		const result = TG.applyTokenLiteral('base', 'primary', '#aBcDeF');
		assert.equal(result.ok, true, result.error);
		assert.equal(State.commands.length, 1);
		assert.equal(State.theme.colors.primary, '#abcdef', 'sync hands resolved color to flat table');
		assert.equal(State.tokenProject.themes.base.tokens.primary.value, '#abcdef', 'graph stores normalized lowercase');

		State.undo();
		assert.equal(State.tokenProject.themes.base.tokens.primary.value, original, 'undo restores old graph');
		assert.equal(State.theme.colors.primary, original, 'undo re-syncs flat colors');
		assert.equal(State.redoableCommands.length, 1);

		State.redo();
		assert.equal(State.tokenProject.themes.base.tokens.primary.value, '#abcdef', 'redo restores new graph');
		assert.equal(State.theme.colors.primary, '#abcdef');
		assert.equal(State.commands.length, 1);
	});
});

// ---------------------------------------------------------------------------
// Group 3: graph <-> flat ZIP consistency and old-package compatibility.
// ---------------------------------------------------------------------------
test('zip-roundtrip', async (t) => {
	const {makeToml, importToml, UZIP} = helpers;

	function buildGraphZip(graph, flatColors, {withGraph = true} = {}) {
		const theme = structuredClone(DEFAULT_THEME);
		theme.name = 'Graph Roundtrip';
		theme.author = 'Tester';
		theme.id = 'p.test.graphroundtrip';
		theme.colors = {...flatColors};
		theme.internal = {inheritedColors: {}};
		if(graph) {
			const resolution = resolveTokenProject(graph, graph.activeTheme);
			for(const k of ROLE_KEYS) {
				if(resolution.origins[k] && resolution.origins[k] !== graph.activeTheme) {
					theme.internal.inheritedColors[k] = true;
				}
			}
		}
		const toml = makeToml(theme, {});
		const obj = {'theme.txt': new TextEncoder().encode(toml)};
		if(withGraph && graph) {
			obj['theme-project.json'] = new TextEncoder().encode(encodeTokenProjectJson(graph));
		}
		return {zip: UZIP.encode(obj), toml, theme};
	}

	await t.test('graph ZIP round-trips and graph resolution equals theme.txt for every role', () => {
		const graph = fullRoleGraph();
		graph.themes.base.tokens.accent = {value: '#336699'};
		graph.themes.dark = {
			parent: 'base',
			tokens: {
				primary: {value: '#112233'},
				onPrimary: {ref: 'primary'},
				background: {value: '#0a0b0d'},
			},
		};
		graph.activeTheme = 'dark';

		const resolution = resolveTokenProject(graph, 'dark');
		const flatColors = Object.fromEntries(ROLE_KEYS.map((k) => [k, resolution.values[k]]));
		assert.equal(flatColors.primary, '#112233');
		assert.equal(flatColors.onPrimary, '#112233', 'alias resolves to child override in flat theme.txt');

		const {zip, toml} = buildGraphZip(graph, flatColors);
		const parsedZip = UZIP.parse(zip);
		assert.ok(parsedZip['theme.txt'], 'zip contains theme.txt');
		assert.ok(parsedZip['theme-project.json'], 'zip contains theme-project.json');

		const imported = importToml(zip, false);
		assert.equal(imported.tokenProjectData.format, 1);
		assert.equal(imported.newTheme.colors.primary, '#112233', 'keyboard gets flat literal, never a ref');
		assert.equal(imported.newTheme.colors.onPrimary, '#112233');
		assert.match(toml, /primary = "#112233"/);
		assert.doesNotMatch(toml, /ref:/, 'theme.txt must not contain ref expressions');

		// Run the exact import reconciliation gate used by src/systems/toml.ts.
		const normalized = normalizeTokenProject(imported.tokenProjectData);
		assertValidTokenProject(normalized, ROLE_KEYS);
		const reconciled = reconcileGraphWithFlatColors(normalized, imported.newTheme.colors, ROLE_KEYS);
		assert.equal(reconciled.values.primary, '#112233');
		assert.equal(reconciled.values.onPrimary, '#112233');

		// The graph file itself survives byte-for-byte as data.
		const graphBack = parseTokenProjectJson(new TextDecoder().decode(parsedZip['theme-project.json']));
		assert.equal(graphBack.activeTheme, 'dark');
		assert.equal(graphBack.themes.dark.tokens.primary.value, '#112233');
		assert.deepEqual(graphBack.themes.dark.tokens.onPrimary, {ref: 'primary'});
	});

	await t.test('mismatched graph/theme.txt is rejected instead of silently choosing one', () => {
		const graph = fullRoleGraph();
		graph.themes.dark = {parent: 'base', tokens: {primary: {value: '#222222'}}};
		graph.activeTheme = 'dark';
		const resolution = resolveTokenProject(graph, 'dark');
		const flatColors = Object.fromEntries(ROLE_KEYS.map((k) => [k, resolution.values[k]]));
		// Deliberately corrupt theme.txt primary while keeping the graph.
		flatColors.primary = '#112233';
		const {zip} = buildGraphZip(graph, flatColors);
		const imported = importToml(zip, true);
		const normalized = normalizeTokenProject(imported.tokenProjectData);
		assert.throws(
			() => reconcileGraphWithFlatColors(normalized, imported.newTheme.colors, ROLE_KEYS),
			(err) => err instanceof TokenProjectError && /primary/.test(err.message) && /mismatch/.test(err.message),
		);
	});

	await t.test('old package without theme-project.json still opens via the importToml path', () => {
		const colors = fullRoleColors(3);
		const theme = structuredClone(DEFAULT_THEME);
		theme.name = 'Old Flat Theme';
		theme.author = 'Old Author';
		theme.id = 'p.old.flat';
		theme.colors = {...colors};
		theme.internal = {inheritedColors: {surfaceTint: true, onPrimary: true}};
		const toml = makeToml(theme, {});
		assert.match(toml, /Format version: 1\.0/);
		assert.match(toml, /surface_tint = "#[0-9a-f]{6}" # inherited/);

		const zip = UZIP.encode({'theme.txt': new TextEncoder().encode(toml)});
		const parsed = UZIP.parse(zip);
		assert.deepEqual(Object.keys(parsed).sort(), ['theme.txt']);

		const imported = importToml(zip, false);
		assert.equal(imported.tokenProjectData, null, 'no graph member -> legacy path');
		assert.equal(imported.newTheme.name, 'Old Flat Theme');
		assert.equal(imported.newTheme.colors.primary, colors.primary.toLowerCase());
		assert.equal(imported.newTheme.internal.inheritedColors.surfaceTint, true, 'inherited comments still parsed');
		assert.equal(imported.newTheme.internal.inheritedColors.onPrimary, true);

		// smol-toml can read the exported flat table and no ref leaked.
		const parsedToml = parseToml(toml);
		assert.equal(parsedToml.colors.primary, colors.primary.toLowerCase());
		for(const v of Object.values(parsedToml.colors)) {
			assert.ok(COLOR_HEX_RE.test(v) || typeof v === 'string' && v.startsWith('#'), 'flat colors are hex');
		}
	});

	await t.test('round-trip export/import then base change reaches override-free variant', () => {
		const graph = {
			format: 1, activeTheme: 'dark',
			themes: {
				base: {parent: null, tokens: {
					accent: {value: '#336699'},
					primary: {ref: 'accent'},
					...Object.fromEntries(ROLE_KEYS.filter((k) => k !== 'primary').map((k, i) => [k, {value: fullRoleColors(2)[k]}])),
				}},
				dark: {parent: 'base', tokens: {accent: {value: '#112233'}}},
				sibling: {parent: 'base', tokens: {}},
			},
		};
		const resolution = resolveTokenProject(graph, 'dark');
		const flat = Object.fromEntries(ROLE_KEYS.map((k) => [k, resolution.values[k]]));
		const {zip} = buildGraphZip(graph, flat);
		const imported = importToml(zip, false);
		const reopened = normalizeTokenProject(imported.tokenProjectData);

		// Simulate editing base.accent after the round trip.
		reopened.themes.base.tokens.accent.value = '#aabbcc';
		const darkAfter = resolveTokenProject(reopened, 'dark');
		const sibAfter = resolveTokenProject(reopened, 'sibling');
		assert.equal(darkAfter.values.primary, '#112233', 'dark accent override shields dark.primary');
		assert.equal(sibAfter.values.primary, '#aabbcc', 'override-free sibling sees the base change');
	});
});

// ---------------------------------------------------------------------------
// Group 4: real browser operation of the color panel + canvas previews +
// undo/redo + saved-project reopen + exported ZIP.
// This group drives task_support/browser.mjs against CHROME_BIN Chrome.
// ---------------------------------------------------------------------------
test('live-preview', async (t) => {
	// Chrome on macOS honors MAC_CHROMIUM_TMPDIR before NSTemporaryDirectory;
	// redirect its singleton temp dir into the sandbox-writable temp area.
	const chromeTmp = mkdtempSync(join(tmpdir(), 'token-chrome-tmp-'));
	process.env.MAC_CHROMIUM_TMPDIR = chromeTmp;
	const downloadDir = mkdtempSync(join(tmpdir(), 'token-live-downloads-'));

	const b = await browser();
	const zipPaths = [];
	try {
		await b.setDownloadPath(downloadDir);
		await b.open(wwwIndex);
		await waitUntil('app globals', () => b.evaluate(`typeof State !== 'undefined' && !!document.querySelector('#menuBar')`));

		const ev = (expression) => b.evaluate(expression);
		const click = (expression) => b.evaluate(`(() => { const el = (${expression}); if(!el) throw new Error('element not found'); el.click(); return true; })()`);

		// Dismiss the automatic About window via its real close button (wait for
		// the 50ms delayed spawn in State.init).
		await waitUntil('about window closed', async () => {
			const found = await ev(`(() => {
				const wins = [...document.querySelectorAll('#windowRoot .win')];
				const about = wins.find(w => w.querySelector('.title')?.textContent === 'About') ?? wins[0];
				if(!about) return false;
				about.querySelector('.bar button').click();
				return true;
			})()`);
			await sleep(150);
			return found && !(await ev(`!![...document.querySelectorAll('#windowRoot .win .title')].find(t => t.textContent === 'About')`));
		});

		// File > New / open project... > Blank project (real menu clicks).
		await click(`[...document.querySelectorAll('#menuBar .strip-label')].find(b => b.textContent.includes('File'))`);
		await waitUntil('new project menu item', () => ev(`!![...document.querySelectorAll('.popup .item button')].find(b => b.textContent.includes('New / open project'))`));
		await click(`[...document.querySelectorAll('.popup .item button')].find(b => b.textContent.includes('New / open project'))`);
		await waitUntil('blank project button', () => ev(`!![...document.querySelectorAll('#windowRoot .win button')].find(b => b.textContent.trim() === 'Blank project')`));
		await click(`[...document.querySelectorAll('#windowRoot .win button')].find(b => b.textContent.trim() === 'Blank project')`);

		await waitUntil('project graph initialized', () => ev(`State.isProjectLoaded === true && !!State.tokenProject && State.tokenProject.format === 1 && document.querySelector('[data-testid="token-theme-select"]')`));
		await waitUntil('43 token rows', () => ev(`document.querySelectorAll('[data-testid^="token-row-"]').length >= ${ROLE_KEYS.length}`));

		// Open the Colors tab of the right panel.
		await click(`[...document.querySelectorAll('.config-panel .tabbed-panel .tab-switcher button')].find(b => b.textContent.trim() === 'Colors')`);
		await waitUntil('theme select populated', () => ev(`document.querySelector('[data-testid="token-theme-select"]').value === 'base'`));

		// Add a child theme "dark" under the current theme (base); it activates.
		await ev(`(() => { const i = document.querySelector('[data-testid="token-new-theme-id"]'); i.value = 'dark'; return true; })()`);
		await click(`document.querySelector('[data-testid="token-add-theme-btn"]')`);
		await waitUntil('dark theme active', () => ev(`State.tokenProject.activeTheme === 'dark' && document.querySelector('[data-testid="token-theme-select"]').value === 'dark' && document.querySelector('[data-testid="token-parent-select"]').value === 'base'`));

		// Give dark its own background literal (used by the Material background pixel).
		await ev(`(() => { document.querySelector('[data-testid="token-hex-background"]').value = '#0a0b0d'; return true; })()`);
		await click(`document.querySelector('[data-testid="token-apply-background"]')`);
		await waitUntil('background override resolved', () => ev(`State.theme.colors.background === '#0a0b0d'`));

		// Make dark.onPrimary a reference to primary through the panel controls.
		await ev(`(() => {
			const m = document.querySelector('[data-testid="token-mode-onPrimary"]');
			m.value = 'ref'; m.dispatchEvent(new Event('change', {bubbles:true}));
			const r = document.querySelector('[data-testid="token-ref-target-onPrimary"]');
			r.value = 'primary'; r.dispatchEvent(new Event('change', {bubbles:true}));
			return true;
		})()`);
		await click(`document.querySelector('[data-testid="token-apply-onPrimary"]')`);
		await waitUntil('onPrimary ref committed', () => ev(`State.tokenProject.themes.dark.tokens.onPrimary?.ref === 'primary' && State.theme.colors.onPrimary === State.theme.colors.primary`));
		assert.equal(await ev(`document.querySelector('[data-testid="token-state-onPrimary"]').textContent`), 'local override');

		// Set dark.primary to the spec color via the literal token editor.
		await ev(`(() => { document.querySelector('[data-testid="token-hex-primary"]').value = '#112233'; return true; })()`);
		await click(`document.querySelector('[data-testid="token-apply-primary"]')`);
		await waitUntil('primary override resolved', () => ev(`State.theme.colors.primary === '#112233' && State.theme.colors.onPrimary === '#112233'`));

		// The panel simultaneously shows effective color, source and override state.
		assert.equal(await ev(`document.querySelector('[data-testid="token-effective-primary"]').textContent`), '#112233');
		assert.match(await ev(`document.querySelector('[data-testid="token-origin-primary"]').textContent`), /dark/);
		assert.equal(await ev(`document.querySelector('[data-testid="token-state-primary"]').textContent`), 'local override');
		assert.equal(await ev(`document.querySelector('[data-testid="token-effective-onPrimary"]').textContent`), '#112233');
		assert.match(await ev(`document.querySelector('[data-testid="token-origin-onPrimary"]').textContent`), /dark/);

		// ---- Material preview: sample the actually rendered canvas pixels ----
		await click(`[...document.querySelectorAll('#wcTabSwitcher .tabbutton')].find(b => b.textContent.includes('Color Preview'))`);
		await sleep(400);
		const materialPrimaryHits = await ev(`(() => {
			const t = WorkCanvas.tabs.find(x => x.tab === 'material');
			const c = t.off.getContext('2d');
			const d = c.getImageData(26, 150, 263, 24).data;
			let hit = 0;
			for (let i = 0; i < d.length; i += 4) {
				if (Math.abs(d[i]-17) <= 10 && Math.abs(d[i+1]-34) <= 10 && Math.abs(d[i+2]-51) <= 10) hit++;
			}
			const bg = Array.from(c.getImageData(2, 2, 1, 1).data.slice(0, 3));
			return {hit, bg, primary: State.theme.colors.primary};
		})()`);
		assert.equal(materialPrimaryHits.primary, '#112233');
		assert.ok(materialPrimaryHits.hit > 800, `material primary button pixels should be #112233, got ${materialPrimaryHits.hit}`);
		assert.deepEqual(materialPrimaryHits.bg, [10, 11, 13], 'material background uses resolved dark.background (#0a0b0d)');

		// ---- Keyboard preview: scan the real QWERTY offscreen render ----
		await click(`[...document.querySelectorAll('#wcTabSwitcher .tabbutton')].find(b => b.textContent.trim().startsWith('QWERTY'))`);
		await sleep(600);
		const keyboardDark = await ev(`(() => {
			const t = WorkCanvas.tabs[0];
			const c = t.off.getContext('2d');
			const d = c.getImageData(0, 0, t.off.width, t.off.height).data;
			let hit = 0;
			for (let i = 0; i < d.length; i += 4) {
				if (d[i+3] > 200 && Math.abs(d[i]-17) <= 12 && Math.abs(d[i+1]-34) <= 12 && Math.abs(d[i+2]-51) <= 12) hit++;
			}
			return {hit, w: t.off.width, h: t.off.height};
		})()`);
		assert.ok(keyboardDark.hit > 200, `keyboard render should contain #112233 action-key pixels, got ${keyboardDark.hit}`);

		// ---- Undo once: the primary override command reverts ----
		await click(`[...document.querySelectorAll('#menuBar .strip-label')].find(b => b.textContent.includes('Edit'))`);
		await waitUntil('undo item enabled', () => ev(`(() => { const b = [...document.querySelectorAll('.popup .item button')].find(x => x.textContent.includes('Undo')); return !!b && !b.disabled; })()`));
		await click(`[...document.querySelectorAll('.popup .item button')].find(b => b.textContent.includes('Undo'))`);
		await waitUntil('primary reverted to base', () => ev(`State.theme.colors.primary === '#b2c8ff' && State.theme.colors.onPrimary === '#b2c8ff'`));
		assert.equal(await ev(`!State.tokenProject.themes.dark.tokens.primary`), true, 'dark primary override removed from graph after undo');

		// Material pixels now show the base primary.
		await click(`[...document.querySelectorAll('#wcTabSwitcher .tabbutton')].find(b => b.textContent.includes('Color Preview'))`);
		await sleep(400);
		const materialUndo = await ev(`(() => {
			const t = WorkCanvas.tabs.find(x => x.tab === 'material');
			const c = t.off.getContext('2d');
			const d = c.getImageData(26, 150, 263, 24).data;
			let hitDark = 0, hitBase = 0;
			for (let i = 0; i < d.length; i += 4) {
				if (Math.abs(d[i]-17) <= 10 && Math.abs(d[i+1]-34) <= 10 && Math.abs(d[i+2]-51) <= 10) hitDark++;
				if (Math.abs(d[i]-178) <= 12 && Math.abs(d[i+1]-200) <= 12 && Math.abs(d[i+2]-255) <= 12) hitBase++;
			}
			return {hitDark, hitBase};
		})()`);
		assert.ok(materialUndo.hitBase > 800, `undo material should show base #b2c8ff, got ${JSON.stringify(materialUndo)}`);
		assert.ok(materialUndo.hitDark < 200, `undo should remove #112233 from material, got ${materialUndo.hitDark}`);

		// Keyboard after undo (switch back and scan).
		await click(`[...document.querySelectorAll('#wcTabSwitcher .tabbutton')].find(b => b.textContent.trim().startsWith('QWERTY'))`);
		await sleep(500);
		const keyboardUndo = await ev(`(() => {
			const t = WorkCanvas.tabs[0];
			const c = t.off.getContext('2d');
			const d = c.getImageData(0, 0, t.off.width, t.off.height).data;
			let hit = 0;
			for (let i = 0; i < d.length; i += 4) {
				if (d[i+3] > 200 && Math.abs(d[i]-17) <= 12 && Math.abs(d[i+1]-34) <= 12 && Math.abs(d[i+2]-51) <= 12) hit++;
			}
			return hit;
		})()`);
		assert.ok(keyboardUndo < 100, `keyboard after undo should lose #112233, got ${keyboardUndo}`);

		// ---- Redo: graph and both previews return to the new colors ----
		await click(`[...document.querySelectorAll('#menuBar .strip-label')].find(b => b.textContent.includes('Edit'))`);
		await click(`[...document.querySelectorAll('.popup .item button')].find(b => b.textContent.includes('Redo'))`);
		await waitUntil('primary redone', () => ev(`State.theme.colors.primary === '#112233'`));
		await click(`[...document.querySelectorAll('#wcTabSwitcher .tabbutton')].find(b => b.textContent.includes('Color Preview'))`);
		await sleep(400);
		const materialRedo = await ev(`(() => {
			const t = WorkCanvas.tabs.find(x => x.tab === 'material');
			const c = t.off.getContext('2d');
			const d = c.getImageData(26, 150, 263, 24).data;
			let hit = 0;
			for (let i = 0; i < d.length; i += 4) {
				if (Math.abs(d[i]-17) <= 10 && Math.abs(d[i+1]-34) <= 10 && Math.abs(d[i+2]-51) <= 10) hit++;
			}
			return hit;
		})()`);
		assert.ok(materialRedo > 800, `redo material should restore #112233, got ${materialRedo}`);

		// ---- Save to IndexedDB and reopen the project: graph must survive ----
		await click(`[...document.querySelectorAll('#menuBar .strip-label')].find(b => b.textContent.includes('File'))`);
		await waitUntil('save item', () => ev(`[...document.querySelectorAll('.popup .item button')].some(b => b.querySelector('.label')?.textContent.trim() === 'Save')`));
		await click(`[...document.querySelectorAll('.popup .item button')].find(b => b.querySelector('.label')?.textContent.trim() === 'Save')`);
		await sleep(1500); // IndexedDB put + auto-accepted alert

		await b.setDownloadPath(downloadDir);
		await b.open(wwwIndex);
		await waitUntil('reloaded app', () => b.evaluate(`typeof State !== 'undefined' && !!document.querySelector('#menuBar')`));
		await waitUntil('reloaded about closed', async () => {
			const found = await ev(`(() => {
				const wins = [...document.querySelectorAll('#windowRoot .win')];
				const about = wins.find(w => w.querySelector('.title')?.textContent === 'About') ?? wins[0];
				if(!about) return false;
				about.querySelector('.bar button').click();
				return true;
			})()`);
			await sleep(150);
			return found && !(await ev(`!![...document.querySelectorAll('#windowRoot .win .title')].find(t => t.textContent === 'About')`));
		});
		await click(`[...document.querySelectorAll('#menuBar .strip-label')].find(b => b.textContent.includes('File'))`);
		await click(`[...document.querySelectorAll('.popup .item button')].find(b => b.textContent.includes('New / open project'))`);
		await waitUntil('recent project button', () => ev(`document.querySelectorAll('#recentProjects button').length >= 1`));
		await click(`document.querySelector('#recentProjects button')`);
		await waitUntil('reopened graph', () => ev(`State.isProjectLoaded === true && State.tokenProject?.activeTheme === 'dark' && State.tokenProject.themes.dark?.tokens?.primary?.value === '#112233' && State.theme.colors.primary === '#112233'`));

		// ---- Real Export window: fix metadata, export, capture the ZIP ----
		await click(`[...document.querySelectorAll('#menuBar .strip-label')].find(b => b.textContent.includes('File'))`);
		await waitUntil('export item', () => ev(`[...document.querySelectorAll('.popup .item button')].some(b => b.textContent.includes('Export theme'))`));
		await click(`[...document.querySelectorAll('.popup .item button')].find(b => b.textContent.includes('Export theme'))`);
		await waitUntil('metadata panel', () => ev(`(() => { const win = document.querySelector('#windowRoot .win:last-child'); return !!win && !!win.querySelector('input[id$="_name"]') && !!win.querySelector('input[id$="_id"]'); })()`));

		await ev(`(() => {
			const win = document.querySelector('#windowRoot .win:last-child');
			const setVal = (sel, v) => { const el = win.querySelector(sel); el.value = v; el.dispatchEvent(new Event('change', {bubbles:true})); };
			setVal('input[id$="_name"]', 'Graph Live Test');
			setVal('input[id$="_author"]', 'Tester');
			setVal('input[id$="_id"]', 'p.tester.graphlivetest');
			return true;
		})()`);
		await sleep(200);
		await click(`[...document.querySelectorAll('#windowRoot .win:last-child button')].find(b => b.textContent.trim() === 'Refresh')`);
		await waitUntil('export button visible', () => ev(`(() => { const b = [...document.querySelectorAll('#windowRoot .win:last-child button')].find(x => x.textContent.trim() === 'Export'); return !!b && b.offsetParent !== null; })()`));

		const findZip = () => readdirSync(downloadDir).find((f) => f.endsWith('.zip'));
		const clickExport = () => click(`[...document.querySelectorAll('#windowRoot .win:last-child button')].find(b => b.textContent.trim() === 'Export')`);
		await clickExport();
		// Contrast warnings (primary == onPrimary here) require a second,
		// force-export click; dialogs are auto-accepted by browser.mjs.
		await sleep(1200);
		if(!findZip()) {
			await clickExport();
		}
		const zipName = await waitUntil('downloaded zip', () => findZip() ?? null, {timeout: 30000});
		zipPaths.push(join(downloadDir, zipName));

		const zipBytes = readFileSync(zipPaths[0]);
		const fdata = UZIP.parse(zipBytes);
		assert.ok(fdata['theme.txt'], 'exported zip has theme.txt');
		assert.ok(fdata['theme-project.json'], 'exported zip has theme-project.json');
		const exportedToml = new TextDecoder().decode(fdata['theme.txt']);
		const exportedGraph = JSON.parse(new TextDecoder().decode(fdata['theme-project.json']));
		assert.match(exportedToml, /primary = "#112233"/, 'export after redo contains resolved new primary');
		const parsedExportToml = parseToml(exportedToml);
		assert.equal(parsedExportToml.colors.primary, '#112233');
		assert.equal(parsedExportToml.colors.on_primary, '#112233');
		for(const v of Object.values(parsedExportToml.colors)) {
			assert.ok(COLOR_HEX_RE.test(v), `exported theme.txt color must be hex, got ${v}`);
		}
		assert.equal(exportedGraph.format, 1);
		assert.equal(exportedGraph.activeTheme, 'dark');
		assert.equal(exportedGraph.themes.base.parent, null);
		assert.equal(exportedGraph.themes.dark.parent, 'base');
		assert.equal(exportedGraph.themes.dark.tokens.primary.value, '#112233');
		assert.deepEqual(exportedGraph.themes.dark.tokens.onPrimary, {ref: 'primary'});
	} finally {
		await b.close().catch(() => {});
		for(const p of zipPaths) rmSync(p, {force: true});
		rmSync(downloadDir, {recursive: true, force: true});
		rmSync(chromeTmp, {recursive: true, force: true});
	}
});
