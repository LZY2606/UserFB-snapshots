// Editable multi-theme token inheritance graph.
//
// A token project is an unexpanded graph of themes.  Each theme has an
// optional parent and a set of token definitions.  A definition is either a
// literal hex color ({value}) or a reference to another token in the same
// theme context ({ref}).  This module is pure: it never touches the DOM and
// never mutates its inputs.

import { DEFAULT_THEME } from "./keyboard/types/Theme";

export const TOKEN_PROJECT_FORMAT = 1;

// Every role used by Theme.colors has to resolve to a real color.
export const COLOR_ROLES: string[] = Object.keys(DEFAULT_THEME.colors);

export type TokenValueDef = {
	value: string;
};
export type TokenRefDef = {
	ref: string;
};
export type TokenDef = TokenValueDef | TokenRefDef;

export type ThemeNode = {
	parent: string | null;
	tokens: { [tokenName: string]: TokenDef };
};

export type TokenProject = {
	format: number;
	activeTheme: string;
	themes: { [themeId: string]: ThemeNode };
};

export type TokenEdge = {
	from: string;
	to: string;
	definedIn: string;
};

export type ResolveResult = {
	// Effective token name -> resolved lowercase hex color.
	values: { [tokenName: string]: string };
	// Token name -> id of the theme nearest to the selected theme that
	// defines it.
	origins: { [tokenName: string]: string };
	// Effective reference edges, sorted by `from`.
	edges: TokenEdge[];
};

export type TokenDiagnostic = {
	code: string;
	theme?: string;
	token?: string;
	path?: string[];
	message: string;
};

export class TokenProjectError extends Error {
	diagnostics: TokenDiagnostic[];
	constructor(diagnostics: TokenDiagnostic[]) {
		super(diagnostics.map((d) => d.message).join("; "));
		this.name = "TokenProjectError";
		this.diagnostics = diagnostics;
	}
}

const HEX_RE = /^#[0-9a-fA-F]{6}(?:[0-9a-fA-F]{2})?$/;

export function normalizeHex(value: unknown): string | null {
	if (typeof value !== "string") return null;
	if (!HEX_RE.test(value)) return null;
	return value.toLowerCase();
}

export function isNonEmptyString(v: unknown): v is string {
	return typeof v === "string" && v.trim().length > 0;
}

function diag(code: string, message: string, theme?: string, token?: string, path?: string[]): TokenDiagnostic {
	return { code, message, theme, token, path };
}

// ---------------------------------------------------------------------------
// Structural validation
// ---------------------------------------------------------------------------

function validateStructure(project: unknown): TokenDiagnostic[] {
	const errors: TokenDiagnostic[] = [];
	if (project === null || typeof project !== "object") {
		errors.push(diag("bad-project", "token project must be an object"));
		return errors;
	}
	const p = project as any;

	if (p.format !== TOKEN_PROJECT_FORMAT) {
		errors.push(diag("bad-format", `unsupported token project format ${JSON.stringify(p.format)} (expected ${TOKEN_PROJECT_FORMAT})`));
	}
	if (!isNonEmptyString(p.activeTheme)) {
		errors.push(diag("bad-active-theme", "activeTheme must be a non-empty string"));
	}

	if (p.themes === null || typeof p.themes !== "object" || Array.isArray(p.themes)) {
		errors.push(diag("bad-themes", "themes must be an object"));
		return errors;
	}

	const themeIds = Object.keys(p.themes);
	if (themeIds.length === 0) {
		errors.push(diag("empty-themes", "themes must contain at least one theme"));
	}

	for (const themeId of themeIds) {
		if (!isNonEmptyString(themeId)) {
			errors.push(diag("bad-theme-id", `theme id must be a non-empty string, got ${JSON.stringify(themeId)}`));
			continue;
		}
		const node = p.themes[themeId];
		if (node === null || typeof node !== "object" || Array.isArray(node)) {
			errors.push(diag("bad-theme", `theme ${JSON.stringify(themeId)} must be an object`, themeId));
			continue;
		}
		if (node.parent !== null && !isNonEmptyString(node.parent)) {
			errors.push(diag("bad-parent", `theme ${JSON.stringify(themeId)}: parent must be null or a non-empty string`, themeId));
		} else if (isNonEmptyString(node.parent) && !(node.parent in p.themes)) {
			errors.push(diag("missing-parent", `theme ${JSON.stringify(themeId)}: parent ${JSON.stringify(node.parent)} does not exist`, themeId));
		} else if (node.parent === themeId) {
			errors.push(diag("parent-cycle", `theme ${JSON.stringify(themeId)} cannot be its own parent`, themeId));
		}

		if (node.tokens === null || typeof node.tokens !== "object" || Array.isArray(node.tokens)) {
			errors.push(diag("bad-tokens", `theme ${JSON.stringify(themeId)}: tokens must be an object`, themeId));
			continue;
		}
		for (const tokenName of Object.keys(node.tokens)) {
			if (!isNonEmptyString(tokenName)) {
				errors.push(diag("bad-token-name", `theme ${JSON.stringify(themeId)}: token names must be non-empty strings`, themeId));
				continue;
			}
			const def = node.tokens[tokenName];
			if (def === null || typeof def !== "object" || Array.isArray(def)) {
				errors.push(diag("bad-token-def", `theme ${JSON.stringify(themeId)} token ${JSON.stringify(tokenName)}: definition must be an object`, themeId, tokenName));
				continue;
			}
			const hasValue = "value" in def;
			const hasRef = "ref" in def;
			if (hasValue === hasRef) {
				errors.push(diag("bad-token-def", `theme ${JSON.stringify(themeId)} token ${JSON.stringify(tokenName)}: definition must contain exactly one of value/ref`, themeId, tokenName));
				continue;
			}
			if (hasValue && normalizeHex(def.value) === null) {
				errors.push(diag("bad-color", `theme ${JSON.stringify(themeId)} token ${JSON.stringify(tokenName)}: invalid color ${JSON.stringify(def.value)} (expected #rrggbb or #rrggbbaa)`, themeId, tokenName));
			}
			if (hasRef && !isNonEmptyString(def.ref)) {
				errors.push(diag("bad-ref", `theme ${JSON.stringify(themeId)} token ${JSON.stringify(tokenName)}: ref must be a non-empty token name`, themeId, tokenName));
			}
		}
	}

	if (isNonEmptyString(p.activeTheme) && !(p.activeTheme in p.themes)) {
		errors.push(diag("missing-active-theme", `activeTheme ${JSON.stringify(p.activeTheme)} does not exist among themes`));
	}

	return errors;
}

function parentChain(project: TokenProject, themeId: string): string[] {
	const chain: string[] = [];
	const seen = new Set<string>();
	let current: string | null = themeId;
	while (current !== null) {
		if (seen.has(current)) {
			throw new TokenProjectError([diag(
				"parent-cycle",
				`parent cycle: ${[...chain, current].map((id) => JSON.stringify(id)).join(" -> ")}`,
				themeId,
				undefined,
				[...chain, current]
			)]);
		}
		if (!(current in project.themes)) {
			throw new TokenProjectError([diag(
				"missing-theme",
				`theme ${JSON.stringify(current)} does not exist`,
				current
			)]);
		}
		seen.add(current);
		chain.push(current);
		current = project.themes[current].parent;
	}
	return chain;
}

// ---------------------------------------------------------------------------
// Resolution with late binding
//
// The nearest definition of a token is found walking from the selected theme
// towards its parents.  When that definition is a ref, the ref target is
// looked up again from the *originally selected* theme, so an override in the
// selected theme can change what an inherited alias points at.  Aliases are
// never expanded eagerly.
// ---------------------------------------------------------------------------

function resolveTokenName(project: TokenProject, selectedTheme: string, chain: string[], name: string, seen: string[], edgeTrail: string[]): string {
	if (seen.includes(name)) {
		const path = [...edgeTrail, `${selectedTheme}.${name}`];
		throw new TokenProjectError([diag(
			"ref-cycle",
			`reference cycle while resolving ${JSON.stringify(selectedTheme)}.${JSON.stringify(seen[0])}: ${path.join(" -> ")}`,
			selectedTheme,
			seen[0],
			path
		)]);
	}

	let origin: string | null = null;
	let def: TokenDef | null = null;
	for (const themeId of chain) {
		const candidate = project.themes[themeId].tokens[name];
		if (candidate !== undefined) {
			origin = themeId;
			def = candidate;
			break;
		}
	}

	if (def === null) {
		throw new TokenProjectError([diag(
			"missing-ref",
			`theme ${JSON.stringify(selectedTheme)} token ${JSON.stringify(seen[0] ?? name)}: reference target ${JSON.stringify(name)} is not defined along the parent chain`,
			selectedTheme,
			seen[0] ?? name,
			[...edgeTrail, `${selectedTheme}.${name}`]
		)]);
	}

	if ("value" in def) {
		const normalized = normalizeHex(def.value);
		if (normalized === null) {
			throw new TokenProjectError([diag(
				"bad-color",
				`theme ${JSON.stringify(origin)} token ${JSON.stringify(name)}: invalid color ${JSON.stringify(def.value)} (expected #rrggbb or #rrggbbaa)`,
				origin ?? undefined,
				name
			)]);
		}
		return normalized;
	}

	// Late binding: the referenced token is resolved from the originally
	// selected theme, not from the theme that defines the alias.
	edgeTrail.push(`${origin}.${name}`);
	return resolveTokenName(project, selectedTheme, chain, def.ref, [...seen, name], edgeTrail);
}

export function resolveTokenProject(project: TokenProject, themeId: string): ResolveResult {
	const structural = validateStructure(project);
	if (structural.length > 0) throw new TokenProjectError(structural);
	if (!isNonEmptyString(themeId) || !(themeId in project.themes)) {
		throw new TokenProjectError([diag("missing-theme", `theme ${JSON.stringify(themeId)} does not exist`, themeId)]);
	}

	const chain = parentChain(project, themeId);

	const effectiveNames = new Set<string>();
	for (const themeIdOfChain of chain) {
		for (const tokenName of Object.keys(project.themes[themeIdOfChain].tokens)) {
			effectiveNames.add(tokenName);
		}
	}

	const values: { [k: string]: string } = {};
	const origins: { [k: string]: string } = {};
	const edges: TokenEdge[] = [];

	for (const name of effectiveNames) {
		let origin: string | null = null;
		let def: TokenDef | null = null;
		for (const tid of chain) {
			const candidate = project.themes[tid].tokens[name];
			if (candidate !== undefined) {
				origin = tid;
				def = candidate;
				break;
			}
		}
		if (origin === null || def === null) continue;
		origins[name] = origin;

		if ("ref" in def) {
			edges.push({ from: name, to: def.ref, definedIn: origin });
		}
		values[name] = resolveTokenName(project, themeId, chain, name, [], []);
	}

	for (const role of COLOR_ROLES) {
		if (!(role in values)) {
			throw new TokenProjectError([diag(
				"missing-role",
				`theme ${JSON.stringify(themeId)}: required color role ${JSON.stringify(role)} has no value along the parent chain`,
				themeId,
				role
			)]);
		}
	}

	edges.sort((a, b) => {
		if (a.from !== b.from) return a.from < b.from ? -1 : 1;
		if (a.to !== b.to) return a.to < b.to ? -1 : 1;
		return a.definedIn < b.definedIn ? -1 : a.definedIn > b.definedIn ? 1 : 0;
	});

	return { values, origins, edges };
}

// Validate the whole graph: every theme must resolve.  Editing calls this
// before committing so a broken sibling or a cycle that only appears in a
// child is reported even while another theme is selected.
export function validateTokenProject(project: unknown): TokenDiagnostic[] {
	const structural = validateStructure(project);
	if (structural.length > 0) return structural;

	const p = project as TokenProject;
	const errors: TokenDiagnostic[] = [];

	const rootThemes = Object.keys(p.themes).filter((id) => p.themes[id].parent === null);
	for (const rootId of rootThemes) {
		const tokens = p.themes[rootId].tokens;
		for (const role of COLOR_ROLES) {
			if (!(role in tokens)) {
				errors.push(diag(
					"missing-role",
					`root theme ${JSON.stringify(rootId)} must define required color role ${JSON.stringify(role)}`,
					rootId,
					role
				));
			}
		}
	}

	for (const themeId of Object.keys(p.themes)) {
		try {
			resolveTokenProject(p, themeId);
		} catch (e) {
			if (e instanceof TokenProjectError) {
				errors.push(...e.diagnostics);
			} else {
				throw e;
			}
		}
	}

	return errors;
}

export function isValidTokenProject(project: unknown): project is TokenProject {
	return validateTokenProject(project).length === 0;
}

// ---------------------------------------------------------------------------
// Graph construction / normalization
// ---------------------------------------------------------------------------

// Build a root theme holding literal values for an already-derived flat color
// table.  Used when migrating old projects: the existing derivation pipeline
// runs first, so no reverse-engineering of old expressions is needed.
export function createRootTokenProject(colors: { [role: string]: string }, rootId = "root", activeTheme?: string): TokenProject {
	const tokens: { [k: string]: TokenDef } = {};
	for (const [name, color] of Object.entries(colors)) {
		const normalized = normalizeHex(color);
		if (normalized === null) {
			throw new TokenProjectError([diag("bad-color", `cannot create root theme: token ${JSON.stringify(name)} has invalid color ${JSON.stringify(color)}`, rootId, name)]);
		}
		tokens[name] = { value: normalized };
	}
	const project: TokenProject = {
		format: TOKEN_PROJECT_FORMAT,
		activeTheme: activeTheme ?? rootId,
		themes: { [rootId]: { parent: null, tokens } }
	};
	const errors = validateTokenProject(project);
	if (errors.length > 0) throw new TokenProjectError(errors);
	return project;
}

// Parse + normalize an untrusted graph (e.g. theme-project.json from a zip).
// Hex literals are lowercased; the normalized graph is fully validated before
// being returned.  The input is never mutated.
export function parseTokenProject(json: unknown): TokenProject {
	if (typeof json === "string") {
		try {
			json = JSON.parse(json);
		} catch (e) {
			throw new TokenProjectError([diag("bad-json", `theme-project.json is not valid JSON: ${(e as Error).message}`)]);
		}
	}
	const structural = validateStructure(json);
	if (structural.length > 0) throw new TokenProjectError(structural);

	const source = json as TokenProject;
	const themes: TokenProject["themes"] = {};
	for (const [themeId, node] of Object.entries(source.themes)) {
		const tokens: { [k: string]: TokenDef } = {};
		for (const [tokenName, def] of Object.entries(node.tokens)) {
			if ("value" in def) {
				const normalized = normalizeHex(def.value);
				if (normalized === null) {
					throw new TokenProjectError([diag("bad-color", `theme ${JSON.stringify(themeId)} token ${JSON.stringify(tokenName)}: invalid color ${JSON.stringify(def.value)}`, themeId, tokenName)]);
				}
				tokens[tokenName] = { value: normalized };
			} else {
				tokens[tokenName] = { ref: def.ref };
			}
		}
		themes[themeId] = { parent: node.parent, tokens };
	}

	const normalized: TokenProject = {
		format: TOKEN_PROJECT_FORMAT,
		activeTheme: source.activeTheme,
		themes
	};
	const errors = validateTokenProject(normalized);
	if (errors.length > 0) throw new TokenProjectError(errors);
	return normalized;
}
