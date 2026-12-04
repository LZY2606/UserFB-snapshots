import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import * as esbuild from 'esbuild-wasm';
import {
	resolveTokenProject, validateTokenProject, normalizeTokenProject,
	tokenProjectFromColors, TokenProjectError, COLOR_ROLES
} from '../core/token-project.ts';
import { DEFAULT_THEME } from '../core/keyboard/types/Theme.ts';
import { browser } from '../task_support/browser.mjs';

const repo = new URL('..', import.meta.url).pathname;

// A roles-complete project: base defines every color role as a literal
// except primary which references the custom semantic token "accent".
function makeProject() {
	const colors = Object.fromEntries(COLOR_ROLES.map(r => [r, '#202020']));
	colors.tertiary = '#a1b2c3';
	const proj = tokenProjectFromColors(colors, 'base');
	proj.themes.base.tokens.accent = { value: '#336699' };
	proj.themes.base.tokens.primary = { ref: 'accent' };
	proj.themes.dark = { parent: 'base', tokens: { accent: { value: '#112233' } } };
	proj.themes.light = { parent: 'base', tokens: {} };
	proj.activeTheme = 'dark';
	return proj;
}

// Bundles editor modules (which pull in .ts, svg-text imports and npm
// packages) into a single file Node can import.
async function loadEditorModules(entrySource) {
	const dir = await mkdtemp(join(tmpdir(), 'token-project-test-'));
	const entry = join(dir, 'entry.mjs');
	const out = join(dir, 'bundle.mjs');
	await writeFile(entry, entrySource);
	await esbuild.build({
		entryPoints: [entry], bundle: true, format: 'esm', target: 'es2022',
		outfile: out, absWorkingDir: repo, nodePaths: [join(repo, 'node_modules')],
		jsxFactory: 'Ui.quickh',
	});
	return import(out);
}

test('late-binding', () => {
	const proj = makeProject();
	const snapshot = structuredClone(proj);

	// Late binding: base.primary refs accent, dark overrides accent, so
	// dark.primary follows dark.accent even though the ref lives in base.
	const dark = resolveTokenProject(proj, 'dark');
	assert.equal(dark.values.primary, '#112233');
	assert.equal(dark.values.accent, '#112233');
	assert.equal(dark.origins.primary, 'base');
	assert.equal(dark.origins.accent, 'dark');
	assert.deepEqual(dark.edges, [{ from: 'primary', to: 'accent', definedIn: 'base' }]);

	// Multi-level inheritance: a grandchild resolves through two hops.
	const proj2 = structuredClone(proj);
	proj2.themes.deep = { parent: 'dark', tokens: {} };
	assert.equal(resolveTokenProject(proj2, 'deep').values.primary, '#112233');

	// Siblings without the override see the base value.
	assert.equal(resolveTokenProject(proj, 'light').values.primary, '#336699');
	assert.equal(resolveTokenProject(proj, 'base').values.primary, '#336699');

	// Resolving the parent first must not permanently expand the alias.
	resolveTokenProject(proj, 'base');
	assert.equal(resolveTokenProject(proj, 'dark').values.primary, '#112233');

	// Changing base.accent affects themes without the override, but not dark.
	const proj3 = structuredClone(proj);
	proj3.themes.base.tokens.accent = { value: '#AABBCC' };
	const norm3 = normalizeTokenProject(proj3);
	assert.equal(norm3.themes.base.tokens.accent.value, '#aabbcc');
	assert.equal(resolveTokenProject(norm3, 'dark').values.primary, '#112233');
	assert.equal(resolveTokenProject(norm3, 'light').values.primary, '#aabbcc');

	// A local override changes only that token; deleting it restores
	// the inherited value.
	const proj4 = structuredClone(proj);
	proj4.themes.dark.tokens.primary = { value: '#ffffff' };
	const dark4 = resolveTokenProject(proj4, 'dark');
	assert.equal(dark4.values.primary, '#ffffff');
	assert.equal(dark4.values.accent, '#112233');
	assert.equal(resolveTokenProject(proj4, 'light').values.primary, '#336699');
	const proj5 = structuredClone(proj4);
	delete proj5.themes.dark.tokens.primary;
	assert.equal(resolveTokenProject(proj5, 'dark').values.primary, '#112233');

	// The resolver does not mutate its input.
	assert.deepEqual(proj, snapshot);
});

test('cycles-history', async () => {
	// A cycle that only exists through a child theme override:
	// base.primary -> accent, child.accent -> primary.
	const cyclic = makeProject();
	cyclic.themes.child = { parent: 'base', tokens: { accent: { ref: 'primary' } } };

	// The base theme on its own is fine.
	assert.equal(resolveTokenProject(cyclic, 'base').values.primary, '#336699');

	// Resolving the child reports the theme and the token path.
	assert.throws(() => resolveTokenProject(cyclic, 'child'), (e) => {
		assert.ok(e instanceof TokenProjectError);
		assert.equal(e.theme, 'child');
		assert.deepEqual(e.path, ['accent', 'primary', 'accent']);
		assert.match(e.message, /child/);
		assert.match(e.message, /accent -> primary -> accent/);
		return true;
	});

	// Validation checks every theme up front, not just the active one.
	const diags = validateTokenProject(cyclic);
	assert.equal(diags.length, 1);
	assert.equal(diags[0].theme, 'child');
	assert.match(diags[0].message, /cycle/);

	// Missing parent themes are reported.
	let d = validateTokenProject({ format: 1, activeTheme: 'a', themes: { a: { parent: 'nope', tokens: {} } } });
	assert.ok(d.some(e => e.theme === 'a' && /'nope'/.test(e.message)));

	// Parent chain cycles are reported.
	d = validateTokenProject({ format: 1, activeTheme: 'a', themes: { a: { parent: 'b', tokens: {} }, b: { parent: 'a', tokens: {} } } });
	assert.ok(d.some(e => /parent chain cycle/.test(e.message)));

	// References to undefined tokens are reported.
	d = validateTokenProject({ format: 1, activeTheme: 'a', themes: { a: { parent: null, tokens: { primary: { ref: 'ghost' } } } } });
	assert.ok(d.some(e => /'ghost'/.test(e.message) && e.path.includes('ghost')));

	// Malformed token expressions are reported with theme and token.
	assert.throws(() => normalizeTokenProject({ format: 1, activeTheme: 'a', themes: { a: { parent: null, tokens: { x: { value: '#12345' } } } } }),
		(e) => e instanceof TokenProjectError && e.theme === 'a' && e.path.includes('x'));
	assert.throws(() => normalizeTokenProject({ format: 1, activeTheme: 'a', themes: { a: { parent: null, tokens: { x: { value: '#112233', ref: 'y' } } } } }), TokenProjectError);
	assert.throws(() => normalizeTokenProject({ format: 1, activeTheme: 'a', themes: { a: { parent: null, tokens: { x: {} } } } }), TokenProjectError);
	assert.throws(() => normalizeTokenProject({ format: 1, activeTheme: 'a', themes: { a: { parent: null, tokens: { x: { ref: '' } } } } }), TokenProjectError);

	// Failed edits through the real commit path must not create undo
	// commands; successful ones must undo/redo cleanly.
	const { State, commitTokenProject } = await loadEditorModules(`
		export { default as State } from ${JSON.stringify(repo + 'src/state.js')};
		export { commitTokenProject } from ${JSON.stringify(repo + 'src/tokencommit.js')};
	`);
	State.isProjectLoaded = true;
	State.theme = { internal: { inheritedColors: {} }, colors: {} };
	State.tokenProject = makeProject();
	const before = structuredClone(State.tokenProject);
	const cmdsBefore = State.commands.length;
	const redoBefore = State.redoableCommands.length;

	const okBad = commitTokenProject('create child-only cycle', (p) => {
		p.themes.dark.tokens.accent = { ref: 'primary' };
	});
	assert.equal(okBad, false);
	assert.equal(State.commands.length, cmdsBefore);
	assert.equal(State.redoableCommands.length, redoBefore);
	assert.deepEqual(State.tokenProject, before);

	const okGood = commitTokenProject('override primary', (p) => {
		p.themes.dark.tokens.primary = { value: '#FFFFFF' };
	});
	assert.equal(okGood, true);
	assert.equal(State.commands.length, cmdsBefore + 1);
	assert.equal(State.tokenProject.themes.dark.tokens.primary.value, '#ffffff');
	State.undo();
	assert.deepEqual(State.tokenProject, before);
	State.redo();
	assert.equal(State.tokenProject.themes.dark.tokens.primary.value, '#ffffff');
});

test('zip-roundtrip', async () => {
	const { importToml, makeToml, UZIP } = await loadEditorModules(`
		export { importToml } from ${JSON.stringify(repo + 'core/toml.ts')};
		export { makeToml } from ${JSON.stringify(repo + 'src/systems/maketoml.js')};
		export { UZIP } from ${JSON.stringify(repo + 'core/vendor/UZIP.js')};
	`);

	const proj = makeProject();
	const res = resolveTokenProject(proj, 'dark');
	const theme = structuredClone(DEFAULT_THEME);
	theme.internal = { inheritedColors: {} };
	for(const role of COLOR_ROLES) theme.colors[role] = res.values[role];

	const enc = new TextEncoder();
	const toml = makeToml(theme, {});
	const zipBytes = UZIP.encode({
		'theme.txt': enc.encode(toml),
		'theme-project.json': enc.encode(JSON.stringify(proj, null, 2)),
	});

	// The graph survives the roundtrip unexpanded, colors match theme.txt.
	const imported = importToml(zipBytes, true);
	assert.deepEqual(imported.tokenProject, normalizeTokenProject(proj));
	assert.equal(imported.tokenProject.themes.base.tokens.primary.ref, 'accent');
	assert.equal(imported.tokenProject.activeTheme, 'dark');
	assert.equal(imported.newTheme.colors.primary, '#112233');
	assert.equal(imported.newTheme.colors.tertiary, '#a1b2c3');

	// After the roundtrip, editing base.accent still derives into
	// unoverridden variants while overridden ones stay put.
	const modified = structuredClone(imported.tokenProject);
	modified.themes.base.tokens.accent = { value: '#aabbcc' };
	assert.equal(resolveTokenProject(modified, 'dark').values.primary, '#112233');
	assert.equal(resolveTokenProject(modified, 'light').values.primary, '#aabbcc');

	// Color comparison is case-insensitive, output is normalized.
	const upperToml = toml.replace('tertiary = "#a1b2c3"', 'tertiary = "#A1B2C3"');
	const upperZip = UZIP.encode({
		'theme.txt': enc.encode(upperToml),
		'theme-project.json': enc.encode(JSON.stringify(proj)),
	});
	const importedUpper = importToml(upperZip, true);
	assert.equal(importedUpper.tokenProject.themes.base.tokens.tertiary.value, '#a1b2c3');

	// A graph that disagrees with theme.txt is rejected.
	const badToml = toml.replace('primary = "#112233"', 'primary = "#115533"');
	const badZip = UZIP.encode({
		'theme.txt': enc.encode(badToml),
		'theme-project.json': enc.encode(JSON.stringify(proj)),
	});
	assert.throws(() => importToml(badZip, true), /does not match theme\.txt for color 'primary'/);

	// A corrupt graph is rejected too.
	const corrupt = structuredClone(proj);
	corrupt.themes.dark.tokens.accent = { ref: 'primary' };
	const corruptZip = UZIP.encode({
		'theme.txt': enc.encode(toml),
		'theme-project.json': enc.encode(JSON.stringify(corrupt)),
	});
	assert.throws(() => importToml(corruptZip, true), /Invalid theme-project\.json.*dark/s);

	// Legacy packages without theme-project.json still open, and the
	// graph is then built from the computed flat colors as root literals.
	const legacyZip = UZIP.encode({ 'theme.txt': enc.encode(toml) });
	const legacy = importToml(legacyZip, true);
	assert.equal(legacy.tokenProject, null);
	assert.equal(legacy.newTheme.colors.primary, '#112233');
	const legacyProj = tokenProjectFromColors(legacy.newTheme.colors, 'base');
	assert.equal(validateTokenProject(legacyProj).length, 0);
	const legacyRes = resolveTokenProject(legacyProj, 'base');
	for(const role of COLOR_ROLES) {
		assert.equal(legacyRes.values[role], legacy.newTheme.colors[role].toLowerCase());
	}
});

test('live-preview', async () => {
	const b = await browser();
	try {
		await b.open(new URL('../www/index.html', import.meta.url).href);
		await b.evaluate(`new Promise((res) => {
			const t = () => (globalThis.State && globalThis.Ui && document.querySelector('#themeSelect')) ? res() : setTimeout(t, 25);
			t();
		})`);
		await b.evaluate(`
			window.__alerts = [];
			window.alert = (m) => { window.__alerts.push(String(m)); };
			window.__set = (el, v) => { el.value = v; el.dispatchEvent(new Event('change', { bubbles: true })); };
		`);

		// Create a blank project through the menu and the dialog.
		await b.evaluate(`
			Ui.menusById['file.new'].action();
			Array.from(document.querySelectorAll('button')).find((x) => x.textContent === 'Blank project').click();
		`);
		await b.evaluate(`new Promise((res) => { const t = () => State.tokenProject ? res() : setTimeout(t, 25); t(); })`);

		// Add a custom semantic token in the base theme and set its value.
		let r = await b.evaluate(`
			Ui.id.newTokenName.value = 'accent';
			Ui.id.addTokenBtn.click();
			const row = document.querySelector('#customTokens [data-token="accent"]');
			__set(row.querySelector('.token-hex'), '#336699');
			State.tokenProject.themes.base.tokens.accent.value
		`);
		assert.equal(r, '#336699');

		// Point base.primary at the token through the row controls.
		r = await b.evaluate(`
			const row = document.querySelector('[data-token="primary"]');
			__set(row.querySelector('.token-mode'), 'ref');
			__set(row.querySelector('.token-ref'), 'accent');
			({ colors: State.theme.colors.primary, resolved: State.tokenResolution.values.primary, origin: State.tokenResolution.origins.primary })
		`);
		assert.deepEqual(r, { colors: '#336699', resolved: '#336699', origin: 'base' });

		// Add a child theme and switch to it.
		r = await b.evaluate(`
			Ui.id.newThemeId.value = 'dark';
			Ui.id.addThemeBtn.click();
			__set(Ui.id.themeSelect, 'dark');
			({ active: State.tokenProject.activeTheme, parent: State.tokenProject.themes.dark.parent })
		`);
		assert.deepEqual(r, { active: 'dark', parent: 'base' });

		// Override accent in the child: primary must follow it (late binding).
		r = await b.evaluate(`
			Ui.id.newTokenName.value = 'accent';
			Ui.id.addTokenBtn.click();
			const row = document.querySelector('#customTokens [data-token="accent"]');
			__set(row.querySelector('.token-hex'), '#112233');
			({ colors: State.theme.colors.primary, resolved: State.tokenResolution.values.primary,
			   primaryOrigin: document.querySelector('[data-token="primary"] .token-origin').textContent,
			   accentOrigin: document.querySelector('#customTokens [data-token="accent"] .token-origin').textContent })
		`);
		assert.equal(r.colors, '#112233');
		assert.equal(r.resolved, '#112233');
		assert.match(r.primaryOrigin, /from base/);
		assert.match(r.accentOrigin, /from dark/);
		assert.match(r.accentOrigin, /override/);

		// Deleting the override restores the inherited value; undo/redo
		// restores and re-applies the override.
		r = await b.evaluate(`
			document.querySelector('#customTokens [data-token="accent"] .token-delete').click();
			State.theme.colors.primary
		`);
		assert.equal(r, '#336699');
		r = await b.evaluate(`State.undo(); State.theme.colors.primary`);
		assert.equal(r, '#112233');
		r = await b.evaluate(`State.redo(); State.theme.colors.primary`);
		assert.equal(r, '#336699');
		await b.evaluate(`
			Ui.id.newTokenName.value = 'accent';
			Ui.id.addTokenBtn.click();
			const row = document.querySelector('#customTokens [data-token="accent"]');
			__set(row.querySelector('.token-hex'), '#112233');
		`);

		// Set keyboardSurface through the color picker; the keyboard
		// preview canvas must render the new color.
		r = await b.evaluate(`
			document.querySelector('[data-token="keyboardSurface"] .color-input').click();
			__set(Ui.id.hexInput, '#0a0b0c');
			Array.from(document.querySelectorAll('#colorPickerActionButtons button')).find((x) => x.textContent === 'Apply').click();
			const tab = WorkCanvas.tabs.find((t) => t.tab === 'keyboard');
			const img = tab.ctx.getImageData(0, 0, tab.off.width, tab.off.height).data;
			let found = false;
			for(let i = 0; i < img.length; i += 4) {
				if(img[i] === 10 && img[i+1] === 11 && img[i+2] === 12) { found = true; break; }
			}
			({ color: State.theme.colors.keyboardSurface, found })
		`);
		assert.equal(r.color, '#0a0b0c');
		assert.equal(r.found, true);

		// Switch to the Material preview tab and set background; the
		// Material preview canvas and the derived colors must follow.
		const before = await b.evaluate(`
			document.querySelectorAll('.tabbutton')[6].click();
			({ bg: State.theme.colors.background, surface: State.theme.colors.surface })
		`);
		r = await b.evaluate(`
			document.querySelector('[data-token="background"] .color-input').click();
			__set(Ui.id.hexInput, '#102030');
			Array.from(document.querySelectorAll('#colorPickerActionButtons button')).find((x) => x.textContent === 'Apply').click();
			const tab = WorkCanvas.tabs.find((t) => t.tab === 'material');
			({ color: State.theme.colors.background, px: Array.from(tab.ctx.getImageData(1, 1, 1, 1).data),
			   surface: State.theme.colors.surface, auto: State.theme.internal.inheritedColors.background === true })
		`);
		assert.equal(r.color, '#102030');
		assert.deepEqual(r.px, [16, 32, 48, 255]);
		assert.equal(r.auto, false);
		assert.notEqual(r.surface, before.surface);

		// Undo restores the old graph and preview; redo re-applies it.
		// Export content follows the same resolved colors.
		r = await b.evaluate(`
			State.undo();
			const tab = WorkCanvas.tabs.find((t) => t.tab === 'material');
			({ color: State.theme.colors.background, px: Array.from(tab.ctx.getImageData(1, 1, 1, 1).data),
			   tomlHas: ThemeTestHooks.makeToml(State.theme, {}).includes('background = "#102030"') })
		`);
		assert.equal(r.color, before.bg);
		assert.equal(r.tomlHas, false);

		r = await b.evaluate(`
			State.redo();
			const toml = ThemeTestHooks.makeToml(State.theme, {});
			const json = JSON.stringify(ThemeTestHooks.buildSyncedTokenProject());
			const tab = WorkCanvas.tabs.find((t) => t.tab === 'material');
			const section = toml.split('[colors]')[1].split('\\n[')[0];
			const values = [...section.matchAll(/= "([^"]*)"/g)].map((m) => m[1]);
			({ color: State.theme.colors.background, px: Array.from(tab.ctx.getImageData(1, 1, 1, 1).data),
			   tomlHas: toml.includes('background = "#102030"'),
			   tomlFlat: values.length > 40 && values.every((v) => /^#[0-9a-f]{6}([0-9a-f]{2})?$/.test(v)),
			   jsonHasDark: json.includes('"dark"'), jsonHasColor: json.includes('#102030') })
		`);
		assert.equal(r.color, '#102030');
		assert.deepEqual(r.px, [16, 32, 48, 255]);
		assert.equal(r.tomlHas, true);
		assert.equal(r.tomlFlat, true);
		assert.equal(r.jsonHasDark, true);
		assert.equal(r.jsonHasColor, true);

		// The flat colors handed to previews and export are the same
		// resolution the panel shows.
		r = await b.evaluate(`
			Object.keys(State.theme.colors).every((k) =>
				State.theme.internal.inheritedColors[k] === true || State.tokenResolution.values[k] === State.theme.colors[k])
		`);
		assert.equal(r, true);

		// Invalid parent edit: rejected with a diagnostic, no undo command.
		r = await b.evaluate(`
			const cmds = State.commands.length;
			__set(Ui.id.parentSelect, '');
			({ unchanged: State.commands.length === cmds, parent: State.tokenProject.themes.dark.parent,
			   alert: window.__alerts[window.__alerts.length - 1] })
		`);
		assert.equal(r.unchanged, true);
		assert.equal(r.parent, 'base');
		assert.match(r.alert, /dark/);

		// Invalid alias edit: a cycle that only exists in the child theme
		// is rejected, keeping graph, previews and undo stack intact.
		r = await b.evaluate(`
			const cmds = State.commands.length;
			const row = document.querySelector('#customTokens [data-token="accent"]');
			__set(row.querySelector('.token-mode'), 'ref');
			__set(row.querySelector('.token-ref'), 'primary');
			({ unchanged: State.commands.length === cmds, accent: State.tokenProject.themes.dark.tokens.accent,
			   primary: State.theme.colors.primary, alert: window.__alerts[window.__alerts.length - 1] })
		`);
		assert.equal(r.unchanged, true);
		assert.deepEqual(r.accent, { value: '#112233' });
		assert.equal(r.primary, '#112233');
		assert.match(r.alert, /dark/);
		assert.match(r.alert, /accent -> primary -> accent/);
	} finally {
		await b.close();
	}
});
