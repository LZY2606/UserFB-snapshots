// Token project: a user-editable theme inheritance graph.
//
// A project holds multiple named themes. Each theme may declare a parent and
// a set of token definitions. A token definition is either a literal color
// ({value: "#rrggbb" | "#rrggbbaa"}) or a reference to another token
// ({ref: "tokenName"}).
//
// Resolution is late-binding: the nearest definition for a token is found by
// walking from the selected theme up its parent chain, but when that
// definition is a reference, the reference target is looked up again starting
// from the originally selected theme (not from the theme the ref was found
// in). Aliases are never permanently expanded, so overriding a token in a
// child theme also changes what inherited refs to that token resolve to.

import { DEFAULT_THEME } from "./keyboard/types/Theme.ts";

export type TokenDefinition = { value: string } | { ref: string };

export type TokenTheme = {
	parent: string | null;
	tokens: Record<string, TokenDefinition>;
};

export type TokenProject = {
	format: 1;
	activeTheme: string;
	themes: Record<string, TokenTheme>;
};

export type TokenEdge = { from: string; to: string; definedIn: string };

export type TokenResolution = {
	values: Record<string, string>;
	origins: Record<string, string>;
	edges: TokenEdge[];
};

// Every one of these roles must end up with a value in every theme.
export const COLOR_ROLES: string[] = Object.keys(DEFAULT_THEME.colors);

export class TokenProjectError extends Error {
	theme: string;
	path: string[];

	constructor(theme: string, path: string[], message: string) {
		super(`theme '${theme}'${path.length > 0 ? `, token ${path.join(" -> ")}` : ""}: ${message}`);
		this.name = "TokenProjectError";
		this.theme = theme;
		this.path = path;
	}
}

const HEX_RE = /^#(?:[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/;

export function isValidHexColor(v: unknown): boolean {
	return typeof v === "string" && HEX_RE.test(v);
}

export function normalizeHexColor(v: string): string {
	return v.toLowerCase();
}

function normalizeTokenDefinition(theme: string, name: string, def: unknown): TokenDefinition {
	if(def === null || typeof def !== "object" || Array.isArray(def)) {
		throw new TokenProjectError(theme, [name], "token definition must be an object with exactly one of 'value' or 'ref'");
	}
	const hasValue = Object.prototype.hasOwnProperty.call(def, "value");
	const hasRef = Object.prototype.hasOwnProperty.call(def, "ref");
	if(hasValue === hasRef) {
		throw new TokenProjectError(theme, [name], "token definition must have exactly one of 'value' or 'ref'");
	}
	if(hasValue) {
		const v = (def as any).value;
		if(!isValidHexColor(v)) {
			throw new TokenProjectError(theme, [name], `invalid color ${JSON.stringify(v)}, expected #rrggbb or #rrggbbaa`);
		}
		return { value: normalizeHexColor(v) };
	}
	const r = (def as any).ref;
	if(typeof r !== "string" || r.length === 0) {
		throw new TokenProjectError(theme, [name], "ref must be a non-empty token name");
	}
	return { ref: r };
}

// Returns a normalized copy of the project (all literal colors lowercased).
// Throws TokenProjectError on malformed structure. Does not mutate the input.
export function normalizeTokenProject(project: unknown): TokenProject {
	if(project === null || typeof project !== "object" || Array.isArray(project)) {
		throw new TokenProjectError("?", [], "token project must be an object");
	}
	const p = project as any;
	if(p.format !== 1) {
		throw new TokenProjectError("?", [], `unsupported token project format ${JSON.stringify(p.format)}`);
	}
	if(typeof p.activeTheme !== "string" || p.activeTheme.length === 0) {
		throw new TokenProjectError("?", [], "activeTheme must be a non-empty string");
	}
	if(p.themes === null || typeof p.themes !== "object" || Array.isArray(p.themes)) {
		throw new TokenProjectError("?", [], "themes must be an object");
	}

	const themes: Record<string, TokenTheme> = {};
	for(const id of Object.keys(p.themes)) {
		if(id.length === 0) {
			throw new TokenProjectError("?", [], "theme id must be a non-empty string");
		}
		const themeIn = p.themes[id];
		if(themeIn === null || typeof themeIn !== "object" || Array.isArray(themeIn)) {
			throw new TokenProjectError(id, [], "theme must be an object");
		}
		const parent = themeIn.parent;
		if(parent !== null && (typeof parent !== "string" || parent.length === 0)) {
			throw new TokenProjectError(id, [], "parent must be null or a non-empty theme id");
		}
		const tokensIn = themeIn.tokens;
		if(tokensIn === null || typeof tokensIn !== "object" || Array.isArray(tokensIn)) {
			throw new TokenProjectError(id, [], "tokens must be an object");
		}
		const tokens: Record<string, TokenDefinition> = {};
		for(const name of Object.keys(tokensIn)) {
			if(name.length === 0) {
				throw new TokenProjectError(id, [], "token name must be a non-empty string");
			}
			tokens[name] = normalizeTokenDefinition(id, name, tokensIn[name]);
		}
		themes[id] = { parent: parent ?? null, tokens };
	}

	return { format: 1, activeTheme: p.activeTheme, themes };
}

// The chain of theme ids from themeId up to the root. Throws on missing
// parents and parent chain cycles.
function chainOf(proj: TokenProject, themeId: string): string[] {
	const chain: string[] = [];
	const seen = new Set<string>();
	let cur: string | null = themeId;
	while(cur !== null) {
		const theme = proj.themes[cur];
		if(theme === undefined) {
			const prev = chain[chain.length - 1];
			throw new TokenProjectError(prev ?? cur, [], `parent theme '${cur}' of theme '${prev}' does not exist`);
		}
		if(seen.has(cur)) {
			throw new TokenProjectError(cur, [], `parent chain cycle detected at theme '${cur}'`);
		}
		seen.add(cur);
		chain.push(cur);
		cur = theme.parent;
	}
	return chain;
}

function resolveToken(proj: TokenProject, chain: string[], themeId: string, name: string) {
	const stack: string[] = [];
	let current = name;
	let origin = "";
	let edge: TokenEdge | null = null;

	for(;;) {
		if(stack.includes(current)) {
			throw new TokenProjectError(themeId, [...stack, current], `token reference cycle: ${[...stack, current].join(" -> ")}`);
		}
		stack.push(current);

		let defTheme: string | null = null;
		let def: TokenDefinition | null = null;
		for(const id of chain) {
			const t = proj.themes[id].tokens[current];
			if(t !== undefined) {
				defTheme = id;
				def = t;
				break;
			}
		}
		if(def === null || defTheme === null) {
			throw new TokenProjectError(themeId, [...stack], `token '${current}' is not defined in theme '${themeId}' or its ancestors`);
		}

		if(stack.length === 1) {
			origin = defTheme;
			if("ref" in def) edge = { from: name, to: def.ref, definedIn: defTheme };
		}

		if("value" in def) {
			return { value: def.value, origin, edge };
		}
		// Late binding: the ref target is resolved from the originally
		// selected theme's chain, not from the theme the ref was found in.
		current = def.ref;
	}
}

// Resolves every token visible from themeId. Returns resolved lowercase
// colors, the theme each token's nearest definition lives in, and the
// effective reference edges (sorted by `from`). Does not mutate the input.
// Throws TokenProjectError naming the theme and token path on failure.
export function resolveTokenProject(project: TokenProject, themeId: string): TokenResolution {
	const proj = normalizeTokenProject(project);
	if(typeof themeId !== "string" || proj.themes[themeId] === undefined) {
		throw new TokenProjectError(String(themeId), [], `theme '${themeId}' does not exist`);
	}

	const chain = chainOf(proj, themeId);

	const tokenNames = new Set<string>();
	for(const id of chain) {
		for(const name of Object.keys(proj.themes[id].tokens)) tokenNames.add(name);
	}

	const values: Record<string, string> = {};
	const origins: Record<string, string> = {};
	const edges: TokenEdge[] = [];

	for(const name of [...tokenNames].sort()) {
		const r = resolveToken(proj, chain, themeId, name);
		values[name] = r.value;
		origins[name] = r.origin;
		if(r.edge !== null) edges.push(r.edge);
	}

	edges.sort((a, b) => a.from < b.from ? -1 : a.from > b.from ? 1 : a.to < b.to ? -1 : a.to > b.to ? 1 : 0);

	return { values, origins, edges };
}

// Validates every theme in the project so broken themes are found before
// they are switched to. Returns a list of diagnostics (empty when valid).
export function validateTokenProject(project: unknown): TokenProjectError[] {
	let proj: TokenProject;
	try {
		proj = normalizeTokenProject(project);
	} catch(e) {
		if(e instanceof TokenProjectError) return [e];
		throw e;
	}

	const diags: TokenProjectError[] = [];

	if(proj.themes[proj.activeTheme] === undefined) {
		diags.push(new TokenProjectError(proj.activeTheme, [], `active theme '${proj.activeTheme}' does not exist`));
	}

	for(const id of Object.keys(proj.themes)) {
		try {
			const res = resolveTokenProject(proj, id);
			for(const role of COLOR_ROLES) {
				if(res.values[role] === undefined) {
					diags.push(new TokenProjectError(id, [role], `color role '${role}' has no value in theme '${id}'`));
				}
			}
		} catch(e) {
			if(e instanceof TokenProjectError) {
				diags.push(e);
			} else {
				throw e;
			}
		}
	}

	return diags;
}

// Builds a single-root-theme project from flat colors, e.g. when opening a
// legacy project. Colors are expected to already be computed through the
// existing derivation flow. Invalid entries are skipped.
export function tokenProjectFromColors(colors: Record<string, string>, themeId = "base"): TokenProject {
	const tokens: Record<string, TokenDefinition> = {};
	for(const k of Object.keys(colors)) {
		const v = colors[k];
		if(isValidHexColor(v)) tokens[k] = { value: normalizeHexColor(v) };
	}
	return { format: 1, activeTheme: themeId, themes: { [themeId]: { parent: null, tokens } } };
}
