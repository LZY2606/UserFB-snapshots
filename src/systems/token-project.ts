// App-side bridge between the pure token graph in core/token-project.ts and
// the editor's mutable State / undo stack.
//
// Every graph mutation goes through commitCandidate(), which validates the
// WHOLE candidate graph (all themes) BEFORE State.execute pushes a history
// command. Invalid edits therefore never touch the undo stack, the current
// preview or the flat color table.

import State from "../state";
import { DEFAULT_THEME } from "../../core/keyboard/types/Theme";
import {
	TokenProject,
	TokenResolution,
	TokenIssue,
	TokenProjectError,
	assertValidTokenProject,
	resolveTokenProject,
	createRootTokenProject,
	withTokenValue,
	withTokenRef,
	withoutToken,
	withThemeParent,
	withActiveTheme,
	addTheme,
} from "../../core/token-project";

export const TOKEN_GRAPH_EVENT = "tokenGraphChanged";
export const TOKEN_GRAPH_DIAGNOSTIC_EVENT = "tokenGraphDiagnostic";

/** The existing Theme.colors roles; every one must resolve for the active theme. */
export const COLOR_ROLE_KEYS: string[] = Object.keys(DEFAULT_THEME.colors);

export interface CommitResult {
	ok: boolean;
	error?: string;
	issues?: TokenIssue[];
}

let lastDiagnostic = "";

export function getDiagnostic(): string {
	return lastDiagnostic;
}

export function emitDiagnostic(message: string): void {
	lastDiagnostic = message;
	State.ev.emit(TOKEN_GRAPH_DIAGNOSTIC_EVENT, message);
}

export function clearDiagnostic(): void {
	if(lastDiagnostic !== "") {
		lastDiagnostic = "";
		State.ev.emit(TOKEN_GRAPH_DIAGNOSTIC_EVENT, "");
	}
}

export function getTokenProject(): TokenProject | null {
	return (State as any).tokenProject ?? null;
}

export function getTokenResolution(): TokenResolution | null {
	return (State as any).tokenResolution ?? null;
}

/**
 * Build the single-root graph for a project that has none (a brand new blank
 * project or an old ZIP / saved project without theme-project.json). The
 * caller must first have run the legacy derivation flow so every color role is
 * a concrete hex value.
 */
export function migrateThemeToGraph(): TokenProject {
	const existing = getTokenProject();
	if(existing) return existing;

	const graph = createRootTokenProject(State.theme.colors as Record<string, string>, "base");
	(State as any).tokenProject = graph;
	return graph;
}

/**
 * Resolve the active theme once and hand the same result to every consumer:
 * the flat State.theme.colors table (keyboard + Material previews and TOML
 * export read this), the synthesized inheritedFlags for the legacy color
 * fields, and the panel's origin/edge display.
 */
export function syncActiveTheme(): TokenResolution {
	const project = getTokenProject();
	if(!project) throw new Error("No token project to sync");

	const resolution = resolveTokenProject(project, project.activeTheme);
	(State as any).tokenResolution = resolution;

	for(const key of COLOR_ROLE_KEYS) {
		const color = resolution.values[key];
		if(typeof color === "string") {
			State.theme.colors[key] = color;
		}
	}

	State.theme.internal ??= {};
	State.theme.internal.inheritedColors ??= {};
	const inherited = State.theme.internal.inheritedColors as Record<string, boolean>;
	for(const key of COLOR_ROLE_KEYS) {
		if(resolution.origins[key] && resolution.origins[key] !== project.activeTheme) {
			inherited[key] = true;
		} else {
			delete inherited[key];
		}
	}

	State.ev.emit(TOKEN_GRAPH_EVENT, resolution);
	return resolution;
}

/**
 * Validate a candidate graph and, only if it is fully valid, swap it in via
 * State.execute so undo/redo restore the previous/new graph and re-sync the
 * flat colors. Returns the outcome for the panel to show diagnostics.
 */
export function commitCandidate(name: string, candidate: TokenProject): CommitResult {
	if(!State.isProjectLoaded) {
		const error = "No project is loaded.";
		emitDiagnostic(error);
		return { ok: false, error };
	}

	try {
		assertValidTokenProject(candidate, COLOR_ROLE_KEYS);
		// Resolve the active theme once more so a validating candidate that
		// passes structural checks still produces a usable color table.
		resolveTokenProject(candidate, candidate.activeTheme);
	} catch(e) {
		const issues = e instanceof TokenProjectError ? e.issues : undefined;
		const message = e instanceof Error ? e.message : String(e);
		emitDiagnostic(message);
		return { ok: false, error: message, issues };
	}

	clearDiagnostic();
	const before = getTokenProject() ? structuredClone(getTokenProject()!) : null;

	State.execute(name,
		() => {
			(State as any).tokenProject = candidate;
			syncActiveTheme();
		},
		() => {
			if(before) (State as any).tokenProject = before;
			syncActiveTheme();
		},
		TOKEN_GRAPH_EVENT
	);

	return { ok: true };
}

function currentGraph(): TokenProject {
	const graph = getTokenProject();
	if(!graph) throw new Error("Token graph is not initialized");
	return graph;
}

export function applyTokenLiteral(themeId: string, tokenName: string, hex: string): CommitResult {
	let candidate: TokenProject;
	try {
		candidate = withTokenValue(currentGraph(), themeId, tokenName, hex);
	} catch(e) {
		const message = e instanceof Error ? e.message : String(e);
		emitDiagnostic(message);
		return { ok: false, error: message };
	}
	return commitCandidate(`Set token ${themeId}.${tokenName} to literal ${candidate.themes[themeId].tokens[tokenName] ? (candidate.themes[themeId].tokens[tokenName] as any).value : hex}`, candidate);
}

export function applyTokenRef(themeId: string, tokenName: string, target: string): CommitResult {
	let candidate: TokenProject;
	try {
		candidate = withTokenRef(currentGraph(), themeId, tokenName, target);
	} catch(e) {
		const message = e instanceof Error ? e.message : String(e);
		emitDiagnostic(message);
		return { ok: false, error: message };
	}
	return commitCandidate(`Set token ${themeId}.${tokenName} to reference ${target}`, candidate);
}

export function clearTokenOverride(themeId: string, tokenName: string): CommitResult {
	const candidate = withoutToken(currentGraph(), themeId, tokenName);
	return commitCandidate(`Clear override ${themeId}.${tokenName}`, candidate);
}

export function changeThemeParent(themeId: string, parent: string | null): CommitResult {
	let candidate: TokenProject;
	try {
		candidate = withThemeParent(currentGraph(), themeId, parent);
	} catch(e) {
		const message = e instanceof Error ? e.message : String(e);
		emitDiagnostic(message);
		return { ok: false, error: message };
	}
	return commitCandidate(`Set parent of theme ${themeId} to ${parent ?? "(none)"}`, candidate);
}

export function switchActiveTheme(themeId: string): CommitResult {
	let candidate: TokenProject;
	try {
		candidate = withActiveTheme(currentGraph(), themeId);
	} catch(e) {
		const message = e instanceof Error ? e.message : String(e);
		emitDiagnostic(message);
		return { ok: false, error: message };
	}
	return commitCandidate(`Switch active theme to ${themeId}`, candidate);
}

/** Add a new theme under `parent` (defaults to the current active theme) and activate it. */
export function addThemeAndActivate(themeId: string, parent?: string | null): CommitResult {
	const current = currentGraph();
	const effectiveParent = parent === undefined ? current.activeTheme : parent;
	let candidate: TokenProject;
	try {
		candidate = addTheme(current, themeId, effectiveParent);
		candidate = withActiveTheme(candidate, themeId);
	} catch(e) {
		const message = e instanceof Error ? e.message : String(e);
		emitDiagnostic(message);
		return { ok: false, error: message };
	}
	return commitCandidate(`Add theme ${themeId}`, candidate);
}

// Expose for browser-driven tests / debugging without relying on module scope.
if(typeof globalThis !== "undefined") {
	(globalThis as any).TokenGraph = {
		TOKEN_GRAPH_EVENT,
		TOKEN_GRAPH_DIAGNOSTIC_EVENT,
		COLOR_ROLE_KEYS,
		getTokenProject,
		getTokenResolution,
		migrateThemeToGraph,
		syncActiveTheme,
		commitCandidate,
		applyTokenLiteral,
		applyTokenRef,
		clearTokenOverride,
		changeThemeParent,
		switchActiveTheme,
		addThemeAndActivate,
		getDiagnostic,
	};
}
