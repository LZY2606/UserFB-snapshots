import Ui from "../ui";
import State from "../state";
import {
	TOKEN_GRAPH_EVENT,
	TOKEN_GRAPH_DIAGNOSTIC_EVENT,
	COLOR_ROLE_KEYS,
	getTokenProject,
	getTokenResolution,
	getDiagnostic,
	applyTokenLiteral,
	applyTokenRef,
	clearTokenOverride,
	changeThemeParent,
	switchActiveTheme,
	addThemeAndActivate,
} from "../systems/token-project";
import { listThemeTokenNames } from "../../core/token-project";

// Editable multi-theme inheritance graph shown at the top of the Colors tab.
// Every mutation goes through the TokenGraph bridge -> State.execute, so undo
// and redo restore the whole graph and the resolved flat colors together.

const rowEls = {};
let rootEl = null;
let themeSelect = null;
let parentSelect = null;
let newThemeIdInput = null;
let addThemeBtn = null;
let diagnosticEl = null;
let refreshScheduled = false;

function setSelectOptions(select, values, selectedValue) {
	const wanted = values.map((v) => String(v));
	const current = select.value;
	const existing = Array.from(select.options).map((o) => o.value);
	if(existing.length === wanted.length && existing.every((v, i) => v === wanted[i])) {
		select.value = wanted.includes(selectedValue) ? selectedValue : (wanted[0] ?? "");
		return;
	}
	select.replaceChildren(...wanted.map((v) => {
		const opt = document.createElement("option");
		opt.value = v;
		opt.textContent = v === "" ? "(none — root theme)" : v;
		return opt;
	}));
	select.value = wanted.includes(selectedValue) ? selectedValue : (wanted[0] ?? "");
}

function showDiagnostic(message) {
	if(!diagnosticEl) return;
	diagnosticEl.textContent = message || "";
	diagnosticEl.classList.toggle("has-error", Boolean(message));
}

function refreshTokenGraphPanel() {
	const project = getTokenProject();
	if(!rootEl) return;

	if(!project) {
		rootEl.classList.add("no-project");
		showDiagnostic("Create or open a project to edit the theme inheritance graph.");
		return;
	}
	rootEl.classList.remove("no-project");
	// Clear the startup empty-state message once a project exists, unless a
	// rejected edit is currently showing a concrete diagnostic.
	if(!getDiagnostic()) showDiagnostic("");

	const resolution = getTokenResolution();
	const active = project.activeTheme;

	setSelectOptions(themeSelect, Object.keys(project.themes), active);
	const parentOptions = ["", ...Object.keys(project.themes).filter((id) => id !== active)];
	setSelectOptions(parentSelect, parentOptions, project.themes[active]?.parent ?? null);

	for(const key of COLOR_ROLE_KEYS) {
		const r = rowEls[key];
		if(!r) continue;

		const localDef = project.themes[active]?.tokens?.[key];
		const isLocal = Boolean(localDef);
		const effective = resolution?.values?.[key] ?? State.theme.colors[key] ?? "";
		const origin = resolution?.origins?.[key] ?? "";
		const edge = resolution?.edges?.find((e) => e.from === key);

		r.chip.textContent = effective || "—";
		r.chip.style.setProperty("--color", effective || "#000000");
		r.chip.setAttribute("data-color", effective || "");

		if(origin) {
			r.origin.textContent = edge ? `${origin} · ref→${edge.to}` : origin;
		} else {
			r.origin.textContent = "—";
		}

		r.state.textContent = isLocal ? "local override" : `inherited${origin ? " from " + origin : ""}`;
		r.state.classList.toggle("is-local", isLocal);
		r.row.dataset.local = isLocal ? "1" : "0";
		r.row.dataset.origin = origin;

		if(isLocal && "ref" in localDef) {
			r.mode.value = "ref";
			r.refTarget.value = localDef.ref;
			r.hex.value = effective;
		} else if(isLocal && "value" in localDef) {
			r.mode.value = "literal";
			r.hex.value = localDef.value;
		} else {
			// No local definition: prefill the literal editor with the
			// currently effective color so applying creates an override.
			r.mode.value = "literal";
			r.hex.value = effective;
		}

		const names = listThemeTokenNames(project, active);
		const refSelected = (isLocal && "ref" in localDef) ? localDef.ref : (edge?.to ?? names[0] ?? "");
		setSelectOptions(r.refTarget, names, refSelected);

		r.hex.style.display = r.mode.value === "literal" ? "" : "none";
		r.refTarget.style.display = r.mode.value === "ref" ? "" : "none";
		r.clearBtn.disabled = !isLocal;
	}
}

// Coalesce the several events one commit emits (sync + State.execute arg).
function scheduleRefresh() {
	if(refreshScheduled) return;
	refreshScheduled = true;
	queueMicrotask(() => {
		refreshScheduled = false;
		refreshTokenGraphPanel();
	});
}

function buildTokenRow(key) {
	const row = <div className="token-row" data-testid={`token-row-${key}`} data-token={key}>
		<span className="token-row-name" title={key}>{key}</span>
		<span className="token-effective-chip" data-testid={`token-effective-${key}`} style="--color: #000000;"></span>
		<span className="token-row-origin" data-testid={`token-origin-${key}`}></span>
		<span className="token-row-state" data-testid={`token-state-${key}`}></span>
		<select className="token-mode-select" data-testid={`token-mode-${key}`} aria-label={`Definition kind for ${key}`}
			onChange={(e) => {
				const r = rowEls[key];
				r.hex.style.display = e.target.value === "literal" ? "" : "none";
				r.refTarget.style.display = e.target.value === "ref" ? "" : "none";
			}}>
			<option value="literal">literal</option>
			<option value="ref">reference</option>
		</select>
		<input type="text" className="token-hex-input" spellcheck={false}
			data-testid={`token-hex-${key}`} aria-label={`Literal color for ${key}`} placeholder="#rrggbb" />
		<select className="token-ref-select" data-testid={`token-ref-target-${key}`} aria-label={`Reference target for ${key}`}></select>
		<button type="button" className="token-apply-btn" data-testid={`token-apply-${key}`}>Apply</button>
		<button type="button" className="token-clear-btn" data-testid={`token-clear-${key}`} title="Delete this theme's override and restore inheritance">Clear override</button>
	</div>;

	const r = {
		row,
		chip: row.querySelector(`[data-testid="token-effective-${key}"]`),
		origin: row.querySelector(`[data-testid="token-origin-${key}"]`),
		state: row.querySelector(`[data-testid="token-state-${key}"]`),
		mode: row.querySelector(`[data-testid="token-mode-${key}"]`),
		hex: row.querySelector(`[data-testid="token-hex-${key}"]`),
		refTarget: row.querySelector(`[data-testid="token-ref-target-${key}"]`),
		applyBtn: row.querySelector(`[data-testid="token-apply-${key}"]`),
		clearBtn: row.querySelector(`[data-testid="token-clear-${key}"]`),
	};
	rowEls[key] = r;

	r.applyBtn.addEventListener("click", () => {
		const project = getTokenProject();
		if(!project) return;
		const active = project.activeTheme;
		let result;
		if(r.mode.value === "ref") {
			result = applyTokenRef(active, key, r.refTarget.value);
		} else {
			result = applyTokenLiteral(active, key, r.hex.value.trim());
		}
		if(!result.ok && result.error) showDiagnostic(result.error);
		scheduleRefresh();
	});

	r.clearBtn.addEventListener("click", () => {
		const project = getTokenProject();
		if(!project) return;
		const result = clearTokenOverride(project.activeTheme, key);
		if(!result.ok && result.error) showDiagnostic(result.error);
		scheduleRefresh();
	});

	return row;
}

function buildTokenGraphPanel() {
	State.ev.listen(TOKEN_GRAPH_EVENT, scheduleRefresh);
	State.ev.listen(TOKEN_GRAPH_DIAGNOSTIC_EVENT, (message) => showDiagnostic(message ?? ""));
	State.ev.listen(State.EV_LOADED, () => scheduleRefresh());

	themeSelect = <select id="tokenThemeSelect" data-testid="token-theme-select" aria-label="Active theme"></select>;
	parentSelect = <select id="tokenParentSelect" data-testid="token-parent-select" aria-label="Parent theme"></select>;
	newThemeIdInput = <input id="tokenNewThemeId" type="text" spellcheck={false} placeholder="new theme id (e.g. dark)"
		data-testid="token-new-theme-id" aria-label="New theme id" />;
	addThemeBtn = <button type="button" id="tokenAddThemeBtn" data-testid="token-add-theme-btn">Add theme</button>;
	diagnosticEl = <div id="tokenGraphDiagnostic" className="token-graph-diagnostic" role="alert" data-testid="token-diagnostic"></div>;

	themeSelect.addEventListener("change", () => {
		const result = switchActiveTheme(themeSelect.value);
		if(!result.ok && result.error) showDiagnostic(result.error);
		scheduleRefresh();
	});

	parentSelect.addEventListener("change", () => {
		const project = getTokenProject();
		if(!project) return;
		const parent = parentSelect.value === "" ? null : parentSelect.value;
		const result = changeThemeParent(project.activeTheme, parent);
		if(!result.ok && result.error) showDiagnostic(result.error);
		scheduleRefresh();
	});

	const addTheme = () => {
		const id = newThemeIdInput.value.trim();
		if(!id) {
			showDiagnostic('Theme id must be a non-empty string.');
			return;
		}
		const result = addThemeAndActivate(id);
		if(result.ok) newThemeIdInput.value = "";
		else if(result.error) showDiagnostic(result.error);
		scheduleRefresh();
	};
	addThemeBtn.addEventListener("click", addTheme);
	newThemeIdInput.addEventListener("keydown", (e) => {
		if(e.key === "Enter") { e.preventDefault(); addTheme(); }
	});

	const rows = COLOR_ROLE_KEYS.map(buildTokenRow);

	rootEl = <div id="tokenGraphPanel" className="token-graph-panel" data-testid="token-graph-panel">
		<h4 className="color-section-header">Theme inheritance</h4>
		<div className="token-graph-bar">
			<label className="token-control">Theme
				{themeSelect}
			</label>
			<label className="token-control">Parent
				{parentSelect}
			</label>
			<label className="token-control token-add-control">New theme
				<span className="token-add-row">
					{newThemeIdInput}
					{addThemeBtn}
				</span>
			</label>
		</div>
		{diagnosticEl}
		<p className="token-graph-hint">
			Colors resolve from the selected theme up its parent chain. A reference found in a parent is still
			looked up from the selected theme (late binding), so a child override can retarget an alias.
		</p>
		<div className="token-row token-row-head">
			<span className="token-row-name">token</span>
			<span className="token-effective-chip"></span>
			<span className="token-row-origin">source</span>
			<span className="token-row-state">override</span>
			<span className="token-mode-select">kind</span>
			<span className="token-hex-input">value / target</span>
			<span className="token-apply-btn"></span>
			<span className="token-clear-btn"></span>
		</div>
		<div id="tokenTokenList" className="token-list" data-testid="token-token-list">
			{rows}
		</div>
	</div>;

	// Initial populate (no project loaded yet -> empty state).
	queueMicrotask(refreshTokenGraphPanel);
	return rootEl;
}

const TokenGraphPanel = {
	build: buildTokenGraphPanel,
	refresh: refreshTokenGraphPanel,
};

export default TokenGraphPanel;
