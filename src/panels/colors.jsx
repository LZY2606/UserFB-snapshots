import Ui from "../ui";
import State from "../state";
import WorkCanvas from "./workcanvas";
import { DEFAULT_THEME } from '../../core/keyboard/types/Theme';
import ColorPickerWindow from "../windows/ColorPickerWindow";
import { InheritableColors, deriveColors } from "../color-derivation";
import { COLOR_ROLES, normalizeHex } from "../../core/token-project";

const ColorsPanel = {
	build: colorsPanel,
	elements: {}
};

const EV_COLOR = "colorEdited";

// Generic color field, still used by the asset config panel and the rectangle
// generator window.  The token editor below reuses it for literal swatches.
export function colorField(name, event, colorPickState, get, preview, set) {
	const updateCol = (_v) => {
		const col = get();
		if(col === undefined || col === null) return;

		const el = colorPickState.element;
		const elpar = el.parentElement;
		el.value = col;

		const isInherited = State.theme.internal?.inheritedColors?.[name] === true;
		if(isInherited) {
			el.classList.add("inherited");
			if(Ui.id.manualColors && elpar.parentElement === Ui.id.manualColors) {
				Ui.id.manualColors.removeChild(elpar);
				Ui.id.autoColors.appendChild(elpar);
			}
		} else {
			el.classList.remove("inherited");
			if(Ui.id.autoColors && elpar.parentElement === Ui.id.autoColors) {
				Ui.id.autoColors.removeChild(elpar);
				Ui.id.manualColors.appendChild(elpar);
			}
		}

		el.dispatchEvent(new InputEvent("input"));
	};
	if(event) State.ev.listen(event, updateCol);
	// The token editor rebuilds its rows itself, so it opts out of the global
	// listeners to avoid accumulating closures on every refresh.
	if(colorPickState.attachLoadListener !== false) {
		State.ev.listen(State.EV_LOADED, updateCol);
	}

	colorPickState.name = name;

	return Ui.namespaced(colorPickState, "colorField", () => <div className="color-field">
		<div type="color" className="color-input" style={`--color: ${get()}`} value={get()} onChange={(e) => {
			set(e.target.value);
		}} onInput={(e) => {
			preview(e.target.value);
			e.target.style.setProperty("--color", e.target.value);
		}} onClick={(e) => {
			e.preventDefault();
			Ui.showWindow(ColorPickerWindow);
			ColorPickerWindow.retargetColorWindow(colorPickState);
		}} onCreate={el => {
			ColorsPanel.elements[name] = el;
			el.addEventListener("inheritReflow", updateCol);
		}} id="element" />
		<label for="element">{name}</label>
	</div>);
}

// Retained for the baseline test harness; the token project is now the source
// of truth, but these still operate on the resolved flat table.
function isInherited(name) {
	return State.theme.internal?.inheritedColors?.[name] === true;
}
function setInherited(name, to) {
	State.theme.internal = State.theme.internal ?? {};
	State.theme.internal.inheritedColors = State.theme.internal.inheritedColors ?? {};
	if(to) {
		State.theme.internal.inheritedColors[name] = true;
	} else {
		delete State.theme.internal.inheritedColors[name];
	}
}
function reflowInheritedColors(ignoreCurrent) {
	for(const [k, v] of Object.entries(InheritableColors)) {
		if(isInherited(k) && (ignoreCurrent===true || ColorPickerWindow.getCurrentElement() !== ColorsPanel.elements[k])) {
			State.theme.colors[k] = v(State.theme.colors);
			ColorsPanel.elements[k]?.dispatchEvent(new CustomEvent("inheritReflow"));
		}
	}
}

// ---------------------------------------------------------------------------
// Editable token inheritance graph
// ---------------------------------------------------------------------------

function activeThemeId() {
	return State.activeThemeId ?? State.tokenProject?.activeTheme;
}

// quickh fires onCreate before option children are attached; defer the select
// value assignment until the element is fully populated.
function selectValue(el, value) {
	queueMicrotask(() => { el.value = value; });
}

function effectiveTokenNames() {
	const names = new Set(COLOR_ROLES);
	const project = State.tokenProject;
	if(project) {
		for(const node of Object.values(project.themes)) {
			for(const token of Object.keys(node.tokens)) names.add(token);
		}
	}
	return [...names].sort((a, b) => {
		const ia = COLOR_ROLES.indexOf(a), ib = COLOR_ROLES.indexOf(b);
		if(ia !== -1 && ib !== -1) return ia - ib;
		if(ia !== -1) return -1;
		if(ib !== -1) return 1;
		return a < b ? -1 : a > b ? 1 : 0;
	});
}

function reportDiagnostics(container, errors) {
	container.replaceChildren();
	if(!errors || errors.length === 0) {
		container.style.display = "none";
		return;
	}
	container.style.display = "block";
	for(const d of errors) {
		container.appendChild(<div className="tp-diagnostic">{d.message}</div>);
	}
}

function tokenRow(container, token, refresh) {
	const themeId = activeThemeId();
	const project = State.tokenProject;
	const resolution = State.tokenResolution;
	const localDef = project.themes[themeId].tokens[token];
	const hasOverride = localDef !== undefined;
	const origin = resolution.origins[token];
	const effective = resolution.values[token];

	const pickState = {
		attachLoadListener: false,
		cancel: () => {
			State.refreshResolvedColors();
		}
	};
	const mode = !hasOverride ? "inherited" : ("ref" in localDef ? "ref" : "literal");

	const swatch = colorField(token, "", pickState,
		() => resolution.values[token] ?? "#000000",
		(v) => {
			// Live preview: touch only the flat table the renderers read.
			// The graph is unchanged, and cancel re-resolves from it.
			State.theme.colors[token] = v;
			WorkCanvas.ev.emit("refresh", `token-preview-${token}`);
		},
		(v) => {
			const result = State.setTokenValue(themeId, token, v);
			if(result.ok) refresh();
			else reportDiagnostics(Ui.id.tpDiagnostics, result.errors);
		}
	);

	const hexInput = <input type="text" className="tp-hex" value={mode === "literal" ? localDef.value : effective}
		onChange={(e) => {
			const v = e.target.value;
			if(normalizeHex(v) === null) {
				reportDiagnostics(Ui.id.tpDiagnostics, [{message: `Invalid color ${JSON.stringify(v)} for ${token}: expected #rrggbb or #rrggbbaa`}]);
				e.target.value = mode === "literal" ? localDef.value : effective;
				return;
			}
			const result = State.setTokenValue(themeId, token, v);
			if(result.ok) refresh();
			else reportDiagnostics(Ui.id.tpDiagnostics, result.errors);
		}} />;

	const refInput = <input type="text" className="tp-ref" list="tpTokenList"
		value={mode === "ref" ? localDef.ref : ""}
		placeholder="token name"
		onChange={(e) => {
			const result = State.setTokenRef(themeId, token, e.target.value);
			if(result.ok) refresh();
			else reportDiagnostics(Ui.id.tpDiagnostics, result.errors);
		}} />;

	const modeSelect = <select className="tp-mode" onCreate={(el) => selectValue(el, mode)} onChange={(e) => {
		const next = e.target.value;
		let result;
		if(next === "literal") {
			result = State.setTokenValue(themeId, token, effective ?? "#000000");
		} else if(next === "ref") {
			// A self alias would be an immediate cycle; default to another
			// available token instead.
			const fallback = effectiveTokenNames().find((name) => name !== token) ?? token;
			result = State.setTokenRef(themeId, token, fallback);
		} else {
			result = State.clearTokenOverride(themeId, token);
		}
		reportDiagnostics(Ui.id.tpDiagnostics, result.ok ? [] : result.errors);
		refresh();
	}}>
		<option value="inherited">Inherited</option>
		<option value="literal">Literal value</option>
		<option value="ref">Reference (alias)</option>
	</select>;

	return <div className="tp-row" data-token={token}>
		{swatch}
		<div className="tp-row-main">
			<div className="tp-row-head">
				<span className="tp-token-name">{token}</span>
				<span className={`tp-origin ${origin === themeId ? "local" : ""}`} title="Theme where the effective value is defined">
					{origin === themeId ? "local override" : `from ${origin}`}
				</span>
			</div>
			<div className="tp-row-edit">
				{modeSelect}
				{mode === "literal" && hexInput}
				{mode === "ref" && refInput}
				<button className="tp-clear" disabled={!hasOverride} onclick={() => {
					const result = State.clearTokenOverride(themeId, token);
					if(result.ok) refresh();
					else reportDiagnostics(Ui.id.tpDiagnostics, result.errors);
				}}>Clear override</button>
			</div>
		</div>
	</div>;
}

function renderTokenRows(container) {
	if(!State.tokenProject) return;
	container.replaceChildren(...effectiveTokenNames().map((token) => tokenRow(container, token, () => {
		renderAll();
	})));
}

function renderThemeToolbar(container) {
	const project = State.tokenProject;
	if(!project) return;
	const current = activeThemeId();
	const themeIds = Object.keys(project.themes);

	const themeSelect = <select id="tpThemeSelect" className="tp-theme-select" onCreate={(el) => selectValue(el, current)} onChange={(e) => {
		State.switchTheme(e.target.value);
		renderAll();
	}}>
		{themeIds.map((id) => <option value={id}>{id}{id === project.activeTheme ? " (active)" : ""}</option>)}
	</select>;

	// The current theme cannot be its own parent...
	const parentOptions = [<option value="">{"(root)"}</option>,
		...themeIds.filter((id) => id !== current).map((id) => <option value={id}>{id}</option>)];
	// ...but a brand new theme may pick any existing theme as parent.
	const newThemeParentOptions = [<option value="">{"(root)"}</option>,
		...themeIds.map((id) => <option value={id}>{id}</option>)];

	const parentSelect = <select id="tpParentSelect" className="tp-parent-select"
		onCreate={(el) => selectValue(el, project.themes[current].parent ?? "")}
		onChange={(e) => {
			const parent = e.target.value === "" ? null : e.target.value;
			const result = State.setThemeParent(current, parent);
			if(result.ok) renderAll();
			else reportDiagnostics(Ui.id.tpDiagnostics, result.errors);
		}}>
		{parentOptions}
	</select>;

	container.replaceChildren(
		<div className="tp-toolbar">
			<div className="tp-toolbar-line">
				<label for="tpThemeSelect">Theme</label>
				{themeSelect}
				<button className="tp-delete-theme" onclick={() => {
					const result = State.deleteTheme(current);
					if(result.ok) renderAll();
					else reportDiagnostics(Ui.id.tpDiagnostics, result.errors);
				}}>Delete theme</button>
			</div>
			<div className="tp-toolbar-line">
				<label for="tpParentSelect">Parent</label>
				{parentSelect}
			</div>
			<div className="tp-toolbar-line">
				<input type="text" id="tpNewThemeId" placeholder="new theme id" />
				<select id="tpNewThemeParent">
					{newThemeParentOptions}
				</select>
				<button onclick={() => {
					const id = Ui.id.tpNewThemeId.value.trim();
					const parent = Ui.id.tpNewThemeParent.value === "" ? null : Ui.id.tpNewThemeParent.value;
					const result = State.addTheme(id, parent);
					if(result.ok) {
						Ui.id.tpNewThemeId.value = "";
						renderAll();
					} else {
						reportDiagnostics(Ui.id.tpDiagnostics, result.errors);
					}
				}}>Add theme</button>
			</div>
			<div className="tp-toolbar-line">
				<input type="text" id="tpNewTokenName" placeholder="new semantic token" />
				<button onclick={() => {
					const name = Ui.id.tpNewTokenName.value.trim();
					const result = State.addToken(current, name);
					if(result.ok) {
						Ui.id.tpNewTokenName.value = "";
						renderAll();
					} else {
						reportDiagnostics(Ui.id.tpDiagnostics, result.errors);
					}
				}}>Add token</button>
			</div>
		</div>
	);
}

function renderAll() {
	if(!State.tokenProject) return;
	renderThemeToolbar(Ui.id.tpToolbar);
	renderTokenRows(Ui.id.tpTokenRows);
	reportDiagnostics(Ui.id.tpDiagnostics, State.tokenDiagnostics);
}

function colorsPanel() {
	State.ev.listen(State.EV_LOADED, renderAll);
	State.ev.listen(State.EV_TOKEN_PROJECT, renderAll);
	State.ev.listen(State.EV_THEME_SWITCH, renderAll);
	State.ev.listen(State.EV_TOKEN_DIAGNOSTICS, (errors) => reportDiagnostics(Ui.id.tpDiagnostics, errors));

	return <div id="colorsPanel">
		<div id="tpToolbar" className="tp-toolbar-root"></div>
		<div id="tpDiagnostics" className="tp-diagnostics" style="display: none;"></div>
		<h4 className="color-section-header">Tokens</h4>
		<div id="tpTokenRows" className="tp-rows"></div>
		<datalist id="tpTokenList">
			{effectiveTokenNames().map((name) => <option value={name}></option>)}
		</datalist>
	</div>;
}

// reflowInheritedColors/setInherited stay module-local; the baseline build
// plugin (task_support/build.mjs) re-exports them for its test harness.
export { deriveColors };
export default ColorsPanel;
