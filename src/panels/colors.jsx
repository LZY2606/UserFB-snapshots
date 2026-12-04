import Ui from "../ui";
import State from "../state";
import WorkCanvas from "./workcanvas";
import { DEFAULT_THEME } from '../../core/keyboard/types/Theme';
import ColorPickerWindow from "../windows/ColorPickerWindow";
import { HEXtoRGB } from "../../core/keyboard/color";
import { fromHCT, toHCT, RGBtoHEX } from "../color";
import { COLOR_ROLES, resolveTokenProject, tokenProjectFromColors } from "../../core/token-project";
import { commitTokenProject, switchActiveTheme, EV_TOKEN, TokenCommit } from "../tokencommit";

const ColorsPanel = {
	build: colorsPanel,
	elements: {}
};

const EV_COLOR = "colorEdited";
export function colorField(name, event, colorPickState, get, preview, set) {
	const updateCol = (_v) => {
		const col = get();
		if(col === undefined || col === null) return;

		const el = colorPickState.element;
		const elpar = el.parentElement;
		// When the field is wrapped in a token row, move the whole row
		// between the manual/auto sections.
		const movable = elpar.parentElement?.classList?.contains("color-token-row") ? elpar.parentElement : elpar;
		el.value = col;

		const isInherited = State.theme.internal.inheritedColors[name] === true;
		if(isInherited) {
			el.classList.add("inherited");
			if(movable.parentElement === Ui.id.manualColors) {
				Ui.id.manualColors.removeChild(movable);
				Ui.id.autoColors.appendChild(movable);
			}
		} else {
			el.classList.remove("inherited");
			if(movable.parentElement === Ui.id.autoColors) {
				Ui.id.autoColors.removeChild(movable);
				Ui.id.manualColors.appendChild(movable);
			}
		}

		el.dispatchEvent(new InputEvent("input"));
	};
	if(event) State.ev.listen(event, updateCol);
	State.ev.listen(State.EV_LOADED, updateCol);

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

function colorSections(name, children) {
	return <div>
		<h4 className="color-section-header">Manual</h4>
		<div id="manualColors" className="color-fields">{children}</div>
		<h4 className="color-section-header">Auto <span className="question-hint" title="These colors derive from other colors by default for easier editing. You can change any of them to manual.">{Ui.iconEl("circle-question", "regular")}</span></h4>
		<div id="autoColors" className="color-fields"></div>
	</div>
}


const reHCT = (params) => {
	return (colors) => {
		const base = params.baseref ?? params.base;
		const light = params.light ?? params.both;
		const dark = params.dark ?? light;
		const ref = params.baseref ?? (params.ref ?? "background");


		const refHct = toHCT(colors[ref] ?? ref);
		const hct = toHCT(colors[base] ?? base);

		let activeOverrides = (refHct.t < 50) ? dark : light;
		activeOverrides = {...activeOverrides};

		let alphaComposite = 1.0;
		for(const k of Object.keys(activeOverrides)) {
			if(k.startsWith("a") && k.length == 2) {
				const tk = k.slice(1);
				activeOverrides[tk] = hct[tk] + activeOverrides[k];
			}
		}
		let newColor = fromHCT({...hct, ...activeOverrides});

		if(alphaComposite < 1.0) {
			let oldRGB = HEXtoRGB(colors[base] ?? base);
			let intermediateRGB = HEXtoRGB(newColor);

			let newRGB = {
				r: intermediateRGB.r * alphaComposite + oldRGB.r * (1 - alphaComposite),
				g: intermediateRGB.g * alphaComposite + oldRGB.g * (1 - alphaComposite),
				b: intermediateRGB.b * alphaComposite + oldRGB.b * (1 - alphaComposite),
				a: 1.0
			}

			newColor = RGBtoHEX(newRGB);
		}

		return newColor;
	};
}

// Loosely based on androidx.compose.material3.tokens.ColorLightTokens and ColorDarkTokens
// These need to be specified in an order where a base color comes before its first use
const InheritableColors = {
	background:                 reHCT({baseref: "keyboardSurface", light: {t: 98}, dark: {t: 6}}),
	surface:                    reHCT({base: "background"}),
	surfaceVariant:             reHCT({base: "background", light: {t: 90, ac: 4, ah: 8}, dark: {t: 30, ac: 4, ah: 8}}),
	inverseSurface:             reHCT({base: "background", light: {t: 20}, dark: {t: 90}}),
	surfaceTint:                reHCT({base: "primary"}),

	onBackground:               reHCT({baseref: "background", light: {t: 10}, dark: {t: 90}}),
	onSurface:                  reHCT({baseref: "surface", light: {t: 10}, dark: {t: 90}}),
	onSurfaceVariant:           reHCT({baseref: "surfaceVariant", light: {t: 30}, dark: {t: 80}}),
	inverseOnSurface:           reHCT({baseref: "background", light: {t: 95}, dark: {t: 20}}),

	inversePrimary:             reHCT({base: "primary", light: {t: 80}, dark: {t: 40}}),

	secondary:                  reHCT({base: "primary", light: {ah: -30, t: 40}, dark: {ah: -30, t: 80}}),
	tertiary:                   reHCT({base: "primary", light: {ah: -90, t: 40}, dark: {ah: -90, t: 80}}),

	onPrimary:                  reHCT({baseref: "primary", light: {t: 10}, dark: {t: 90}}),
	onSecondary:                reHCT({baseref: "secondary", light: {t: 20}, dark: {t: 100}}),
	onTertiary:                 reHCT({baseref: "tertiary", light: {t: 20}, dark: {t: 100}}),

	primaryContainer:           reHCT({base: "primary", light: {t: 90}, dark: {t: 30}}),
	secondaryContainer:         reHCT({base: "secondary", light: {t: 90}, dark: {t: 30}}),
	tertiaryContainer:          reHCT({base: "tertiary", light: {t: 90}, dark: {t: 30}}),

	onPrimaryContainer:         reHCT({baseref: "primaryContainer", light: {t: 10}, dark: {t: 90}}),
	onSecondaryContainer:       reHCT({baseref: "secondaryContainer", light: {t: 10}, dark: {t: 90}}),
	onTertiaryContainer:        reHCT({baseref: "tertiaryContainer", light: {t: 10}, dark: {t: 90}}),

	error:                      reHCT({base: "#FF0000", light: {t: 40}, dark: {t: 80}}),
	errorContainer:             reHCT({baseref: "error", light: {t: 30}, dark: {t: 90}}),

	onError:                    reHCT({baseref: "error", light: {t: 20}, dark: {t: 100}}),
	onErrorContainer:           reHCT({baseref: "errorContainer", light: {t: 10}, dark: {t: 90}}),

	outline:                    reHCT({base: "surface", light: {t: 50, a: 0.8}, dark: {t: 60, a: 0.8}}),
	outlineVariant:             reHCT({base: "surface", light: {t: 80, a: 0.4}, dark: {t: 30, a: 0.4}}),

	scrim:                      reHCT({base: "surface", both: {t: 0}}),

	surfaceBright:              reHCT({base: "surface", light: {t: 98}, dark: {t: 24}}),
	surfaceDim:                 reHCT({base: "surface", light: {t: 87}, dark: {t: 6}}),
	surfaceContainer:           reHCT({baseref: "surface", light: {at: -4}, dark: {at: 6}}),
	surfaceContainerHigh:       reHCT({baseref: "surfaceContainer", light: {at: -2}, dark: {at: 5}}),
	surfaceContainerHighest:    reHCT({baseref: "surfaceContainer", light: {at: -4}, dark: {at: 10}}),
	surfaceContainerLow:        reHCT({baseref: "surfaceContainer", light: {at: 2},  dark: {at: -2}}),
	surfaceContainerLowest:     reHCT({baseref: "surfaceContainer", light: {at: 6},  dark: {at: -8}}),

	keyboardSurfaceDim:         reHCT({baseref: "surfaceContainer", light: {at: -4}, dark: {at: -8}}),
	keyboardContainerVariant:   reHCT({baseref: "keyboardContainer", light: {at: -8}, dark: {at: -5}}),
	onKeyboardContainer:        reHCT({baseref: "keyboardContainer", light: {aa: 0.5, t: 10}, dark: {aa: 0.5, t: 90}}),
	keyboardPress:              reHCT({base: "inversePrimary"}),
	keyboardContainerPressed:   reHCT({base: "outline", both: {a: 0.33}}),
	onKeyboardContainerPressed: reHCT({base: "outline", both: {a: 0}}),
};

function reflowInheritedColors(ignoreCurrent) {
	for(const [k, v] of Object.entries(InheritableColors)) {
		if(isInherited(k) && (ignoreCurrent===true || ColorPickerWindow.getCurrentElement() !== ColorsPanel.elements[k])) {
			State.theme.colors[k] = v(State.theme.colors);
			ColorsPanel.elements[k]?.dispatchEvent(new CustomEvent("inheritReflow"));
		}
	}
}

function isInherited(name) {
	return State.theme.internal.inheritedColors[name] === true;
}

function setInherited(name, to) {
	if(to) {
		State.theme.internal.inheritedColors[name] = true;
	} else {
		delete State.theme.internal.inheritedColors[name];
	}
}

// Computes the flat colors through the existing derivation flow without
// touching State, used to build a token graph from a legacy project.
function computeDerivedColors(colors, inheritedColors) {
	const out = { ...colors };
	for(const [k, v] of Object.entries(InheritableColors)) {
		if(inheritedColors[k] === true) out[k] = v(out);
	}
	return out;
}

// Builds the token graph from the current flat colors when a project
// has none (new projects, legacy imports, old saves).
function ensureTokenProject() {
	if(State.tokenProject) return;
	const inherited = State.theme.internal?.inheritedColors ?? {};
	const colors = computeDerivedColors(State.theme.colors, inherited);
	Object.assign(State.theme.colors, colors);
	State.tokenProject = tokenProjectFromColors(colors, "base");
}

// Resolves the active theme once and hands the resulting color roles to
// the keyboard preview, the Material preview and the export alike.
function applyTokenResolution() {
	if(!State.tokenProject) return;
	const res = resolveTokenProject(State.tokenProject, State.tokenProject.activeTheme);
	State.tokenResolution = res;
	for(const k of Object.keys(State.theme.colors)) {
		if(res.values[k] !== undefined) State.theme.colors[k] = res.values[k];
	}
	reflowInheritedColors(true);
	State.ev.emit(EV_COLOR, "tokenProject");
	WorkCanvas.ev.emit("refresh", "tokenProject");
}

const tokenRows = {};

function currentTokenDef(k) {
	return State.tokenProject?.themes[State.tokenProject.activeTheme]?.tokens[k];
}

function commitTokenRef(k, target) {
	commitTokenProject(`Set ${k} to reference ${target}`, (proj, internal) => {
		proj.themes[proj.activeTheme].tokens[k] = { ref: target };
		if(internal.inheritedColors) delete internal.inheritedColors[k];
	});
}

function wireTokenRow(k, row, isRole) {
	row.isRole = isRole;
	row.mode.addEventListener("change", () => {
		const v = row.mode.value;
		const cur = currentTokenDef(k);
		const curMode = cur ? ("value" in cur ? "value" : "ref") : "inherit";
		if(v === curMode) return;

		if(v === "inherit") {
			commitTokenProject(`Clear override of ${k}`, (proj) => {
				delete proj.themes[proj.activeTheme].tokens[k];
			});
		} else if(v === "value") {
			const value = State.tokenResolution?.values?.[k] ?? "#000000";
			commitTokenProject(`Set ${k} to literal`, (proj, internal) => {
				proj.themes[proj.activeTheme].tokens[k] = { value };
				if(internal.inheritedColors) delete internal.inheritedColors[k];
			});
		} else if(v === "ref") {
			const target = row.ref.value.trim();
			if(target.length === 0) {
				// No target yet, wait for the user to type one.
				row.ref.style.display = "";
				row.ref.focus();
				return;
			}
			commitTokenRef(k, target);
		}
	});
	row.ref.addEventListener("change", () => {
		const target = row.ref.value.trim();
		if(target.length === 0) {
			refreshTokenUi();
			return;
		}
		commitTokenRef(k, target);
	});
	if(row.hex) {
		row.hex.addEventListener("change", () => {
			commitTokenProject(`Set ${k} to literal`, (proj, internal) => {
				proj.themes[proj.activeTheme].tokens[k] = { value: row.hex.value.trim() };
				if(internal.inheritedColors) delete internal.inheritedColors[k];
			});
		});
	}
}

function updateTokenRow(k, row) {
	const proj = State.tokenProject;
	const def = proj.themes[proj.activeTheme].tokens[k];
	const mode = def ? ("value" in def ? "value" : "ref") : "inherit";
	row.mode.value = mode;
	row.ref.style.display = mode === "ref" ? "" : "none";
	if(def && "ref" in def) row.ref.value = def.ref;
	if(row.hex) {
		row.hex.style.display = mode === "value" ? "" : "none";
		if(def && "value" in def) row.hex.value = def.value;
	}
	if(row.swatch) {
		row.swatch.style.setProperty("--color", State.tokenResolution?.values?.[k] ?? "transparent");
	}

	const origin = State.tokenResolution?.origins?.[k];
	const parts = [origin ? `from ${origin}` : "unresolved"];
	if(def) parts.push("override");
	if(row.isRole && isInherited(k)) parts.push("auto");
	row.origin.innerText = parts.join(" • ");
}

function buildCustomTokenRow(t) {
	const row = {};
	const el = <div className="color-token-row custom-token-row" data-token={t}>
		<div className="token-swatch"></div>
		<label>{t}</label>
		<span className="token-origin"></span>
		<select className="token-mode">
			<option value="inherit">inherit</option>
			<option value="value">value</option>
			<option value="ref">ref</option>
		</select>
		<input className="token-ref" type="text" list="tokenNameList" placeholder="token" />
		<input className="token-hex" type="text" placeholder="#rrggbb" />
		<button className="token-delete" title={`Delete token ${t}`}>{Ui.iconEl("trash")}</button>
	</div>;
	row.swatch = el.querySelector(".token-swatch");
	row.origin = el.querySelector(".token-origin");
	row.mode = el.querySelector(".token-mode");
	row.ref = el.querySelector(".token-ref");
	row.hex = el.querySelector(".token-hex");
	el.querySelector(".token-delete").addEventListener("click", () => {
		commitTokenProject(`Delete token ${t}`, (proj) => {
			delete proj.themes[proj.activeTheme].tokens[t];
		});
	});
	wireTokenRow(t, row, false);
	updateTokenRow(t, row);
	return el;
}

function refreshTokenUi() {
	const proj = State.tokenProject;
	if(!proj || !Ui.id.themeSelect) return;

	const ids = Object.keys(proj.themes).sort();
	Ui.id.themeSelect.replaceChildren(...ids.map(id => <option value={id}>{id}</option>));
	Ui.id.themeSelect.value = proj.activeTheme;

	Ui.id.parentSelect.replaceChildren(...["", ...ids.filter(id => id !== proj.activeTheme)]
		.map(id => <option value={id}>{id === "" ? "(none)" : id}</option>));
	Ui.id.parentSelect.value = proj.themes[proj.activeTheme].parent ?? "";

	for(const k of Object.keys(tokenRows)) {
		updateTokenRow(k, tokenRows[k]);
	}

	const customTokens = Object.keys(proj.themes[proj.activeTheme].tokens)
		.filter(t => !COLOR_ROLES.includes(t))
		.sort();
	Ui.id.customTokens.replaceChildren(...customTokens.map(t => buildCustomTokenRow(t)));

	const tokenNames = new Set();
	for(const id of ids) {
		for(const t of Object.keys(proj.themes[id].tokens)) tokenNames.add(t);
	}
	Ui.id.tokenNameList.replaceChildren(...[...tokenNames].sort().map(n => <option value={n}></option>));
}

function colorsPanel() {
	TokenCommit.onApplied = () => applyTokenResolution();

	State.ev.listen(State.EV_LOADED, () => {
		ensureTokenProject();
		applyTokenResolution();
		refreshTokenUi();
	});

	State.ev.listen(EV_TOKEN, (kind, message) => {
		if(Ui.id.themeDiag) Ui.id.themeDiag.innerText = kind === "error" ? message : "";
		refreshTokenUi();
	});

	return <div id="colorsPanel">
		<h4 className="color-section-header">Theme</h4>
		<div id="themeBar">
			<div className="theme-bar-row">
				<label>Theme</label>
				<select id="themeSelect" onChange={(e) => {
					switchActiveTheme(e.target.value);
				}}></select>
				<input id="newThemeId" type="text" placeholder="new theme id" />
				<button id="addThemeBtn" onClick={() => {
					const id = Ui.id.newThemeId.value.trim();
					if(id.length === 0) return;
					const ok = commitTokenProject(`Add theme ${id}`, (proj) => {
						if(proj.themes[id]) throw new Error(`theme '${id}' already exists`);
						proj.themes[id] = { parent: proj.activeTheme, tokens: {} };
					});
					if(ok) Ui.id.newThemeId.value = "";
				}}>Add theme</button>
			</div>
			<div className="theme-bar-row">
				<label>Parent</label>
				<select id="parentSelect" onChange={(e) => {
					const v = e.target.value;
					commitTokenProject(`Set parent of ${State.tokenProject.activeTheme}`, (proj) => {
						proj.themes[proj.activeTheme].parent = v === "" ? null : v;
					});
				}}></select>
				<span id="themeDiag"></span>
			</div>
		</div>
		{colorSections("Colors", Object.keys(DEFAULT_THEME.colors).map(k => {
			const resetToAuto = {"name": "Reset to auto", "action": () => {
				const oldColor = colorPickState.originalColor ?? State.theme.colors[k];
				State.execute(`Make color ${k} automatic`,
					() => {
						setInherited(k, true);
						reflowInheritedColors(true);
						colorPickState.originalColor = State.theme.colors[k];
						WorkCanvas.ev.emit("refresh", `forward-inherit${k}`);
					},
					() => {
						setInherited(k, false);
						State.theme.colors[k] = oldColor;
						colorPickState.originalColor = State.theme.colors[k];
						reflowInheritedColors();
						WorkCanvas.ev.emit("refresh", `backward-inherit${k}`);
					},
					EV_COLOR
				);
			}}
			let colorPickState = {
				getActions: () => {
					const result = []
					if(!isInherited(k) && InheritableColors[k] !== undefined) {
						result.push(resetToAuto);
					}
					return result;
				},
				cancel: () => {
					reflowInheritedColors(true);
					WorkCanvas.ev.emit("refresh", `cancel-${k}`);
				}
			};
			const row = {};
			tokenRows[k] = row;
			const field = colorField(k, EV_COLOR, colorPickState,
				() => State.theme.colors[k],
				(v) => {
					const newCol = v;
					if(State.theme.colors[k] !== newCol) {
						colorPickState.originalColor = colorPickState.originalColor ?? State.theme.colors[k];
						State.theme.colors[k] = newCol;
						reflowInheritedColors();
						WorkCanvas.ev.emit("refresh", `preview${k}`);
					}
				},
				(v) => {
					const ok = commitTokenProject(`Change color ${k}`, (proj, internal) => {
						proj.themes[proj.activeTheme].tokens[k] = { value: v };
						if(internal.inheritedColors) delete internal.inheritedColors[k];
					});
					if(ok) colorPickState.originalColor = State.theme.colors[k];
				}
			);
			const el = <div className="color-token-row" data-token={k}>
				{field}
				<span className="token-origin"></span>
				<select className="token-mode">
					<option value="inherit">inherit</option>
					<option value="value">value</option>
					<option value="ref">ref</option>
				</select>
				<input className="token-ref" type="text" list="tokenNameList" placeholder="token" />
			</div>;
			row.origin = el.querySelector(".token-origin");
			row.mode = el.querySelector(".token-mode");
			row.ref = el.querySelector(".token-ref");
			wireTokenRow(k, row, true);
			return el;
		}))}
		<h4 className="color-section-header">Custom tokens <span className="question-hint" title="Extra semantic tokens that color roles can reference.">{Ui.iconEl("circle-question", "regular")}</span></h4>
		<div id="customTokens"></div>
		<div className="theme-bar-row">
			<input id="newTokenName" type="text" placeholder="token name" />
			<button id="addTokenBtn" onClick={() => {
				const name = Ui.id.newTokenName.value.trim();
				if(name.length === 0) return;
				const ok = commitTokenProject(`Add token ${name}`, (proj) => {
					if(proj.themes[proj.activeTheme].tokens[name]) throw new Error(`token '${name}' is already defined in theme '${proj.activeTheme}'`);
					proj.themes[proj.activeTheme].tokens[name] = { value: State.tokenResolution?.values?.[name] ?? "#000000" };
				});
				if(ok) Ui.id.newTokenName.value = "";
			}}>Add token</button>
		</div>
		<datalist id="tokenNameList"></datalist>
	</div>
}

export default ColorsPanel;
