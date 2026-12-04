import State from "./state";
import { normalizeTokenProject, validateTokenProject } from "../core/token-project";

// Emitted whenever the token project graph changes (commit, undo/redo,
// theme switch) or when an edit is rejected ("error").
export const EV_TOKEN = "tokenGraphChanged";

export const TokenCommit = {
	// Set by the colors panel: re-resolves the active theme into
	// State.theme.colors and refreshes previews.
	onApplied: null,
};

function showDiagnostic(err) {
	const message = err?.message ?? String(err);
	State.ev.emit(EV_TOKEN, "error", message);
	if(typeof alert === "function") alert("Invalid theme edit: " + message);
}

function applyGraph(project, internal) {
	State.tokenProject = project;
	if(internal !== undefined) State.theme.internal = internal;
	if(TokenCommit.onApplied !== null) TokenCommit.onApplied();
}

// Commits a graph edit through State.execute so it participates in
// undo/redo. `mutate` receives a draft of the token project and of
// theme.internal. The edited project is normalized and every theme is
// validated before committing; invalid edits keep the current graph,
// the previews and the undo stack untouched, and report a diagnostic.
// Returns true when the edit was committed.
export function commitTokenProject(description, mutate) {
	if(!State.isProjectLoaded || !State.tokenProject) {
		showDiagnostic(new Error("No project with a token graph is loaded"));
		return false;
	}

	const oldProject = State.tokenProject;
	const oldInternal = State.theme.internal;

	const draft = structuredClone(oldProject);
	const internalDraft = structuredClone(oldInternal ?? {});

	try {
		mutate(draft, internalDraft);
	}catch(e) {
		showDiagnostic(e);
		return false;
	}

	let normalized;
	try {
		normalized = normalizeTokenProject(draft);
		const diags = validateTokenProject(normalized);
		if(diags.length > 0) throw diags[0];
	}catch(e) {
		showDiagnostic(e);
		return false;
	}

	State.execute(description,
		() => applyGraph(normalized, internalDraft),
		() => applyGraph(oldProject, oldInternal),
		EV_TOKEN
	);
	return true;
}

// Switches the active theme and re-resolves. Not an undoable edit, but
// the active theme is persisted with the project.
export function switchActiveTheme(id) {
	const proj = State.tokenProject;
	if(!proj || !proj.themes[id]) return false;
	if(proj.activeTheme === id) return true;

	State.tokenProject = { ...proj, activeTheme: id };
	if(TokenCommit.onApplied !== null) TokenCommit.onApplied();
	State.ev.emit(EV_TOKEN, "switch", id);
	return true;
}

// The graph as written to theme-project.json on export: auto-derived
// color roles of the active theme are synced from the current flat
// colors so the graph always resolves to the same colors as theme.txt.
export function buildSyncedTokenProject() {
	const proj = structuredClone(State.tokenProject);
	const active = proj.themes[proj.activeTheme];
	const inherited = State.theme.internal?.inheritedColors ?? {};
	for(const k of Object.keys(State.theme.colors)) {
		const v = State.theme.colors[k];
		if(inherited[k] === true && typeof v === "string" && v.startsWith("#")) {
			active.tokens[k] = { value: v.toLowerCase() };
		}
	}
	return proj;
}
