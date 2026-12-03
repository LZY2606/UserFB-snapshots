// User-editable multi-theme token inheritance graph for the FUTO Keyboard
// Theme Editor.
//
// The graph is stored as a plain JSON-serializable project:
//
//   { format: 1, activeTheme: 'dark',
//     themes: {
//       base: { parent: null, tokens: { accent: { value: '#336699' },
//                                      primary: { ref: 'accent' } } },
//       dark: { parent: 'base', tokens: { accent: { value: '#112233' } } }
//     } }
//
// Resolution is late-bound: a token name is looked up from the selected
// theme up its parent chain to find the nearest definition, but whenever a
// inherited definition is a `ref`, the ref target is looked up starting from
// the originally selected theme again (never from the theme that defined the
// alias). Aliases are therefore never permanently expanded while evaluating a
// parent theme.

export const TOKEN_PROJECT_FORMAT = 1;
export const TOKEN_PROJECT_FILE_NAME = 'theme-project.json';

// Only six-digit (#rrggbb) or eight-digit (#rrggbbaa) hex colors are accepted.
export const COLOR_HEX_RE = /^#(?:[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/;

export interface TokenValueDef {
	value: string;
}

export interface TokenRefDef {
	ref: string;
}

export type TokenDef = TokenValueDef | TokenRefDef;

export interface ThemeTokenGraph {
	parent: string | null;
	tokens: Record<string, TokenDef>;
}

export interface TokenProject {
	format: 1;
	activeTheme: string;
	themes: Record<string, ThemeTokenGraph>;
}

export interface TokenEdge {
	/** Token name carrying the ref. */
	from: string;
	/** Token name the ref points at. */
	to: string;
	/** Theme id where the effective (nearest) ref definition lives. */
	definedIn: string;
}

export interface TokenResolution {
	/** Every token visible from the selected theme, resolved to a lowercase hex color. */
	values: Record<string, string>;
	/** Nearest defining theme id for each token name. */
	origins: Record<string, string>;
	/** Effective ref edges, sorted by `from`. */
	edges: TokenEdge[];
}

export type TokenIssueCode =
	| 'bad-project'
	| 'bad-format'
	| 'bad-active-theme'
	| 'bad-theme'
	| 'bad-theme-id'
	| 'bad-parent'
	| 'missing-parent'
	| 'parent-cycle'
	| 'bad-token-name'
	| 'bad-definition'
	| 'bad-color'
	| 'bad-ref'
	| 'missing-ref'
	| 'ref-cycle'
	| 'missing-role'
	| 'graph-flat-mismatch';

export interface TokenIssue {
	code: TokenIssueCode;
	/** Theme id the issue was detected in/for, when applicable. */
	themeId?: string;
	/** Token name involved, when applicable. */
	token?: string;
	/** Machine-ish path segments, e.g. ['themes','child','tokens','accent']. */
	path: string[];
	/** Human readable diagnostic that always names the theme and token path. */
	message: string;
}

export class TokenProjectError extends Error {
	issues: TokenIssue[];

	constructor(issues: TokenIssue[]) {
		super(issues.map((i) => i.message).join('\n'));
		this.name = 'TokenProjectError';
		this.issues = issues;
	}
}

function isPlainObject(v: unknown): v is Record<string, any> {
	return typeof v === 'object' && v !== null && !Array.isArray(v);
}

/** True when `input` is a accepted 6/8 digit hex color (any case). */
export function isHexColor(input: unknown): input is string {
	return typeof input === 'string' && COLOR_HEX_RE.test(input);
}

/**
 * Validate a hex color and return its canonical lowercase form.
 * Throws a {@link TokenProjectError} carrying a path when invalid.
 */
export function normalizeHexColor(input: unknown, context?: { themeId?: string; token?: string; path?: string[] }): string {
	if (!isHexColor(input)) {
		const path = context?.path ?? ['colors'];
		const where = context?.themeId ? `theme "${context.themeId}"` : 'project';
		const tok = context?.token ? ` token "${context.token}"` : '';
		throw new TokenProjectError([{
			code: 'bad-color',
			themeId: context?.themeId,
			token: context?.token,
			path: [...path, String(input)],
			message: `Invalid color ${JSON.stringify(input)} at ${where}${tok}: expected #RRGGBB or #RRGGBBAA hex`,
		}]);
	}
	return '#' + input.slice(1).toLowerCase();
}

export function cloneTokenProject(project: TokenProject): TokenProject {
	return structuredClone(project);
}

function issue(partial: TokenIssue): TokenIssue {
	return { path: [], message: '', ...partial };
}

/**
 * Parse `theme-project.json` text. Values are canonicalized to lowercase;
 * full graph validation is performed separately by {@link validateTokenProject}.
 */
export function parseTokenProjectJson(text: string): TokenProject {
	let raw: unknown;
	try {
		raw = JSON.parse(text);
	} catch (e) {
		throw new TokenProjectError([issue({
			code: 'bad-project',
			path: ['theme-project.json'],
			message: `theme-project.json is not valid JSON: ${(e as Error).message}`,
		})]);
	}
	return normalizeTokenProject(raw);
}

/**
 * Return a clean, canonicalized copy of a graph: hex values lowercased.
 * Malformed color values throw with theme/token paths; structural validation
 * is left to {@link validateTokenProject}.
 */
export function normalizeTokenProject(input: unknown): TokenProject {
	if (!isPlainObject(input) || !isPlainObject(input.themes)) {
		throw new TokenProjectError([issue({
			code: 'bad-project',
			path: ['theme-project.json'],
			message: 'theme-project.json must be an object with a "themes" map',
		})]);
	}

	const themes: Record<string, ThemeTokenGraph> = {};
	for (const [themeId, theme] of Object.entries(input.themes as Record<string, unknown>)) {
		if (!isPlainObject(theme) || !isPlainObject(theme.tokens)) {
			// Keep the raw shape so validation can report the precise problem.
			themes[themeId] = { parent: null, tokens: {} } as ThemeTokenGraph;
			continue;
		}
		const tokens: Record<string, TokenDef> = {};
		for (const [tokenName, def] of Object.entries(theme.tokens as Record<string, unknown>)) {
			if (isPlainObject(def) && typeof def.value === 'string') {
				tokens[tokenName] = { value: normalizeHexColor(def.value, { themeId, token: tokenName }) };
			} else if (isPlainObject(def) && typeof def.ref === 'string') {
				tokens[tokenName] = { ref: def.ref };
			} else {
				// Preserve malformed definitions for the validator to diagnose.
				tokens[tokenName] = (def ?? {}) as TokenDef;
			}
		}
		themes[themeId] = {
			parent: typeof theme.parent === 'string' || theme.parent === null ? (theme.parent as string | null) : null,
			tokens,
		};
	}

	return {
		format: TOKEN_PROJECT_FORMAT,
		activeTheme: typeof input.activeTheme === 'string' ? input.activeTheme : '',
		themes,
	};
}

/** Serialize a graph to the `theme-project.json` file content. */
export function encodeTokenProjectJson(project: TokenProject): string {
	return JSON.stringify(project, null, 2) + '\n';
}

/**
 * Build a single-root graph from an already-materialized flat color table
 * (the output of the legacy derivation flow). Every color becomes a literal;
 * the old HCT expressions are intentionally not reconstructed.
 */
export function createRootTokenProject(colors: Record<string, string>, rootId: string = 'base'): TokenProject {
	const tokens: Record<string, TokenDef> = {};
	for (const [name, color] of Object.entries(colors)) {
		tokens[name] = { value: normalizeHexColor(color, { themeId: rootId, token: name, path: ['themes', rootId, 'tokens', name, 'value'] }) };
	}
	return {
		format: TOKEN_PROJECT_FORMAT,
		activeTheme: rootId,
		themes: { [rootId]: { parent: null, tokens } },
	};
}

/**
 * Validate the ENTIRE graph (every theme, not just the active one) and return
 * all diagnostics. Checks: project shape, non-empty ids/names, exactly one of
 * value/ref per definition, hex format, existing parents, parent-chain cycles,
 * missing refs and ref cycles that only appear through a child override.
 *
 * `requiredTokens` lists color roles that must resolve for every theme
 * (the existing `Theme.colors` roles).
 */
export function validateTokenProject(project: unknown, requiredTokens: readonly string[] = []): TokenIssue[] {
	const issues: TokenIssue[] = [];

	if (!isPlainObject(project)) {
		return [issue({ code: 'bad-project', path: [], message: 'Token project must be a JSON object' })];
	}

	if (project.format !== TOKEN_PROJECT_FORMAT) {
		issues.push(issue({
			code: 'bad-format',
			path: ['format'],
			message: `Unsupported token project format ${JSON.stringify(project.format)}; expected format ${TOKEN_PROJECT_FORMAT}`,
		}));
	}

	if (typeof project.activeTheme !== 'string' || project.activeTheme.length === 0) {
		issues.push(issue({ code: 'bad-active-theme', path: ['activeTheme'], message: 'activeTheme must be a non-empty theme id' }));
	} else if (!isPlainObject(project.themes) || !(project.activeTheme in project.themes)) {
		issues.push(issue({
			code: 'bad-active-theme',
			themeId: project.activeTheme,
			path: ['activeTheme'],
			message: `activeTheme "${project.activeTheme}" does not exist in themes`,
		}));
	}

	if (!isPlainObject(project.themes)) {
		issues.push(issue({ code: 'bad-project', path: ['themes'], message: 'themes must be an object mapping theme ids to theme graphs' }));
		return dedupeIssues(issues);
	}

	const themes = project.themes as Record<string, unknown>;

	for (const themeId of Object.keys(themes)) {
		if (themeId.length === 0) {
			issues.push(issue({ code: 'bad-theme-id', path: ['themes', ''], message: 'Theme id must be a non-empty string' }));
			continue;
		}
		const theme = themes[themeId];
		if (!isPlainObject(theme)) {
			issues.push(issue({ code: 'bad-theme', themeId, path: ['themes', themeId], message: `Theme "${themeId}" must be an object with parent and tokens` }));
			continue;
		}

		if (theme.parent !== null && (typeof theme.parent !== 'string' || theme.parent.length === 0)) {
			issues.push(issue({
				code: 'bad-parent', themeId, path: ['themes', themeId, 'parent'],
				message: `Theme "${themeId}" has an invalid parent (must be null or a non-empty theme id)`,
			}));
		} else if (typeof theme.parent === 'string' && !(theme.parent in themes)) {
			issues.push(issue({
				code: 'missing-parent', themeId, path: ['themes', themeId, 'parent'],
				message: `Theme "${themeId}" references parent theme "${theme.parent}", which does not exist`,
			}));
		}

		if (!isPlainObject(theme.tokens)) {
			issues.push(issue({ code: 'bad-theme', themeId, path: ['themes', themeId, 'tokens'], message: `Theme "${themeId}" has no tokens map` }));
			continue;
		}

		for (const tokenName of Object.keys(theme.tokens as Record<string, unknown>)) {
			if (tokenName.length === 0) {
				issues.push(issue({ code: 'bad-token-name', themeId, path: ['themes', themeId, 'tokens', ''], message: `Theme "${themeId}" contains an empty token name` }));
			}
			const def = (theme.tokens as Record<string, unknown>)[tokenName];
			const basePath = ['themes', themeId, 'tokens', tokenName];
			if (!isPlainObject(def)) {
				issues.push(issue({ code: 'bad-definition', themeId, token: tokenName, path: basePath, message: `Theme "${themeId}" token "${tokenName}" definition must be an object with exactly one of value or ref` }));
				continue;
			}
			const hasValue = Object.prototype.hasOwnProperty.call(def, 'value');
			const hasRef = Object.prototype.hasOwnProperty.call(def, 'ref');
			if (hasValue === hasRef) {
				issues.push(issue({
					code: 'bad-definition', themeId, token: tokenName, path: basePath,
					message: `Theme "${themeId}" token "${tokenName}" must define exactly one of "value" or "ref" (got ${hasValue && hasRef ? 'both' : 'neither'})`,
				}));
			}
			if (hasValue) {
				if (!isHexColor(def.value)) {
					issues.push(issue({
						code: 'bad-color', themeId, token: tokenName, path: [...basePath, 'value'],
						message: `Theme "${themeId}" token "${tokenName}" has invalid color ${JSON.stringify(def.value)}: expected #RRGGBB or #RRGGBBAA`,
					}));
				}
			}
			if (hasRef) {
				if (typeof def.ref !== 'string' || def.ref.length === 0) {
					issues.push(issue({
						code: 'bad-ref', themeId, token: tokenName, path: [...basePath, 'ref'],
						message: `Theme "${themeId}" token "${tokenName}" ref must be a non-empty token name`,
					}));
				}
			}
		}
	}

	// Parent-chain cycles for every theme.
	for (const themeId of Object.keys(themes)) {
		if (!isPlainObject(themes[themeId])) continue;
		const chain = safeParentChain(project as TokenProject, themeId, issues);
		if (chain === null) continue;
	}

	// Full late-bound resolution for every theme so child-only ref cycles and
	// missing references are caught while editing, before switching to it.
	for (const themeId of Object.keys(themes)) {
		if (!isPlainObject(themes[themeId])) continue;
		const analysis = analyzeTheme(project as TokenProject, themeId, requiredTokens);
		for (const i of analysis.issues) issues.push(i);
	}

	return dedupeIssues(issues);
}

export function assertValidTokenProject(project: unknown, requiredTokens: readonly string[] = []): asserts project is TokenProject {
	const issues = validateTokenProject(project, requiredTokens);
	if (issues.length > 0) throw new TokenProjectError(issues);
}

function dedupeIssues(issues: TokenIssue[]): TokenIssue[] {
	const seen = new Set<string>();
	const out: TokenIssue[] = [];
	for (const i of issues) {
		const key = i.code + '|' + i.themeId + '|' + i.token + '|' + i.message;
		if (seen.has(key)) continue;
		seen.add(key);
		out.push(i);
	}
	return out;
}

/**
 * Walk the parent chain from `startId` (selected theme first). Returns the
 * chain or null after recording a missing-parent/cycle issue.
 */
function safeParentChain(project: TokenProject, startId: string, issues?: TokenIssue[]): string[] | null {
	const chain: string[] = [];
	const position = new Map<string, number>();
	let cur: string | null = startId;
	while (cur !== null && cur !== undefined) {
		if (typeof cur !== 'string' || cur.length === 0) {
			const msg = `Parent chain from theme "${startId}" contains an invalid theme id`;
			issues?.push(issue({ code: 'bad-parent', themeId: startId, path: ['themes', String(cur), 'parent'], message: msg }));
			return null;
		}
		if (position.has(cur)) {
			const cycle = [...chain.slice(position.get(cur)!), cur];
			const msg = `Parent chain cycle detected for theme "${startId}": ${cycle.join(' -> ')}`;
			issues?.push(issue({ code: 'parent-cycle', themeId: startId, path: ['themes', ...cycle, 'parent'], message: msg }));
			return null;
		}
		const theme = project.themes[cur];
		if (!theme) {
			const msg = `Theme "${startId}" parent chain reaches missing theme "${cur}"`;
			issues?.push(issue({ code: 'missing-parent', themeId: startId, path: ['themes', cur], message: msg }));
			return null;
		}
		position.set(cur, chain.length);
		chain.push(cur);
		cur = theme.parent ?? null;
	}
	return chain;
}

/** Parent chain for a theme; throws {@link TokenProjectError} on structural chain problems. */
export function getThemeChain(project: TokenProject, themeId: string): string[] {
	const collected: TokenIssue[] = [];
	const chain = safeParentChain(project, themeId, collected);
	if (chain === null) throw new TokenProjectError(collected.length ? collected : [issue({
		code: 'bad-theme', themeId, path: ['themes', themeId], message: `Theme "${themeId}" cannot be resolved`,
	})]);
	return chain;
}

/** Token names visible from a theme, ordered root-first (stable for dropdowns). */
export function listThemeTokenNames(project: TokenProject, themeId: string): string[] {
	const chain = getThemeChain(project, themeId);
	const names: string[] = [];
	const seen = new Set<string>();
	for (let i = chain.length - 1; i >= 0; i--) {
		for (const name of Object.keys(project.themes[chain[i]].tokens ?? {})) {
			if (!seen.has(name)) {
				seen.add(name);
				names.push(name);
			}
		}
	}
	return names;
}

interface EffectiveDef {
	themeId: string;
	def: TokenDef;
}

function findEffectiveDef(chain: string[], project: TokenProject, tokenName: string): EffectiveDef | null {
	for (const themeId of chain) {
		const def = project.themes[themeId]?.tokens?.[tokenName];
		if (def !== undefined) return { themeId, def };
	}
	return null;
}

interface Analysis {
	resolution: TokenResolution;
	issues: TokenIssue[];
}

function analyzeTheme(project: TokenProject, themeId: string, requiredTokens: readonly string[]): Analysis {
	const issues: TokenIssue[] = [];
	const chain = safeParentChain(project, themeId, issues);
	if (chain === null) {
		return { resolution: { values: {}, origins: {}, edges: [] }, issues };
	}

	// Union of token names along the chain, root-first for stable ordering.
	const names: string[] = [];
	const nameSet = new Set<string>();
	for (let i = chain.length - 1; i >= 0; i--) {
		for (const name of Object.keys(project.themes[chain[i]].tokens ?? {})) {
			if (!nameSet.has(name)) {
				nameSet.add(name);
				names.push(name);
			}
		}
	}

	const values: Record<string, string> = {};
	const origins: Record<string, string> = {};
	const edges: TokenEdge[] = [];

	for (const name of names) {
		const effective = findEffectiveDef(chain, project, name);
		if (!effective) continue; // cannot happen: name came from the chain
		origins[name] = effective.themeId;
		if ('ref' in effective.def && typeof (effective.def as TokenRefDef).ref === 'string') {
			edges.push({ from: name, to: (effective.def as TokenRefDef).ref, definedIn: effective.themeId });
		}
	}
	edges.sort((a, b) => (a.from < b.from ? -1 : a.from > b.from ? 1 : 0));

	const CYCLE = Symbol('cycle');
	const MISSING = Symbol('missing');
	const BAD = Symbol('bad');

	const resolveName = (name: string, stack: string[]): string => {
		if (stack.includes(name)) {
			const start = stack.indexOf(name);
			const cycle = [...stack.slice(start), name];
			issues.push(issue({
				code: 'ref-cycle',
				themeId,
				token: name,
				path: [themeId, ...cycle],
				message: `Reference cycle in theme "${themeId}": ${cycle.join(' -> ')} (refs are resolved late-bound from "${themeId}")`,
			}));
			throw CYCLE;
		}
		stack.push(name);
		const effective = findEffectiveDef(chain, project, name);
		if (!effective) {
			issues.push(issue({
				code: 'missing-ref',
				themeId,
				token: name,
				path: [themeId, 'tokens', name],
				message: `Theme "${themeId}" references token "${name}", but no definition exists in "${themeId}" or its parent chain`,
			}));
			throw MISSING;
		}
		const { themeId: defTheme, def } = effective;
		if ('value' in def) {
			const v = (def as TokenValueDef).value;
			if (!isHexColor(v)) {
				issues.push(issue({
					code: 'bad-color', themeId: defTheme, token: name,
					path: ['themes', defTheme, 'tokens', name, 'value'],
					message: `Theme "${defTheme}" token "${name}" has invalid color ${JSON.stringify(v)}`,
				}));
				throw BAD;
			}
			return '#' + v.slice(1).toLowerCase();
		}
		const target = (def as TokenRefDef).ref;
		if (typeof target !== 'string' || target.length === 0) {
			issues.push(issue({
				code: 'bad-ref', themeId: defTheme, token: name,
				path: ['themes', defTheme, 'tokens', name, 'ref'],
				message: `Theme "${defTheme}" token "${name}" has an invalid ref`,
			}));
			throw BAD;
		}
		// Late binding: every hop restarts lookup from the selected theme's chain.
		return resolveName(target, stack);
	};

	for (const name of names) {
		try {
			values[name] = resolveName(name, []);
		} catch (e) {
			if (e !== CYCLE && e !== MISSING && e !== BAD) throw e;
		}
	}

	for (const role of requiredTokens) {
		if (typeof values[role] !== 'string') {
			issues.push(issue({
				code: 'missing-role', themeId, token: role,
				path: ['themes', themeId, 'tokens', role],
				message: `Theme "${themeId}" cannot resolve required color role "${role}" from its parent chain`,
			}));
		}
	}

	return { resolution: { values, origins, edges }, issues: dedupeIssues(issues) };
}

/**
 * Resolve the graph for one selected theme using late-bound ref lookup.
 * Returns the full value table, per-token origins and effective ref edges.
 * Does not mutate the input. Throws {@link TokenProjectError} with theme/token
 * path diagnostics for any problem affecting this theme.
 */
export function resolveTokenProject(project: TokenProject, themeId: string): TokenResolution {
	if (!isPlainObject(project) || !isPlainObject(project.themes)) {
		throw new TokenProjectError([issue({ code: 'bad-project', path: [], message: 'Token project is not a valid graph object' })]);
	}
	const analysis = analyzeTheme(project, themeId, []);
	if (analysis.issues.length > 0) throw new TokenProjectError(analysis.issues);
	return analysis.resolution;
}

/**
 * Compare a resolved graph against the flat `theme.txt` color table for every
 * existing Theme color role. Returns the resolution or throws with a precise
 * mismatch diagnostic when the two disagree. Used when re-importing a ZIP that
 * carries theme-project.json.
 */
export function reconcileGraphWithFlatColors(
	graph: TokenProject,
	flatColors: Record<string, string>,
	roleKeys: readonly string[],
): TokenResolution {
	const resolution = resolveTokenProject(graph, graph.activeTheme);
	const mismatches: TokenIssue[] = [];
	for (const role of roleKeys) {
		const graphColor = resolution.values[role];
		const flat = flatColors?.[role];
		if (typeof graphColor !== 'string') {
			mismatches.push(issue({
				code: 'graph-flat-mismatch', themeId: graph.activeTheme, token: role,
				path: ['theme-project.json', 'theme.txt', role],
				message: `Graph for active theme "${graph.activeTheme}" does not resolve color role "${role}"`,
			}));
			continue;
		}
		let flatNormalized: string;
		try {
			flatNormalized = normalizeHexColor(flat, { token: role, path: ['theme.txt', 'colors', role] });
		} catch {
			mismatches.push(issue({
				code: 'graph-flat-mismatch', themeId: graph.activeTheme, token: role,
				path: ['theme.txt', 'colors', role],
				message: `theme.txt color role "${role}" is not a valid hex color (${JSON.stringify(flat)}), cannot match graph value ${graphColor}`,
			}));
			continue;
		}
		if (flatNormalized !== graphColor) {
			mismatches.push(issue({
				code: 'graph-flat-mismatch', themeId: graph.activeTheme, token: role,
				path: ['theme-project.json', 'theme.txt', role],
				message: `Color role "${role}" mismatch between theme-project.json (${graphColor}) and theme.txt (${flatNormalized}); refusing to import an inconsistent package`,
			}));
		}
	}
	if (mismatches.length > 0) throw new TokenProjectError(dedupeIssues(mismatches));
	return resolution;
}

// ---------------------------------------------------------------------------
// Pure immutable edit helpers. Each returns a new project; callers validate the
// candidate (via validateTokenProject / assertValidTokenProject) before
// committing it to the editor history.
// ---------------------------------------------------------------------------

export function withTokenValue(project: TokenProject, themeId: string, tokenName: string, hex: string): TokenProject {
	const next = cloneTokenProject(project);
	if (!next.themes[themeId]) throw new TokenProjectError([issue({ code: 'bad-theme', themeId, path: ['themes', themeId], message: `Cannot edit token in missing theme "${themeId}"` })]);
	const value = normalizeHexColor(hex, { themeId, token: tokenName });
	next.themes[themeId].tokens[tokenName] = { value };
	return next;
}

export function withTokenRef(project: TokenProject, themeId: string, tokenName: string, target: string): TokenProject {
	const next = cloneTokenProject(project);
	if (!next.themes[themeId]) throw new TokenProjectError([issue({ code: 'bad-theme', themeId, path: ['themes', themeId], message: `Cannot edit token in missing theme "${themeId}"` })]);
	if (typeof target !== 'string' || target.length === 0) {
		throw new TokenProjectError([issue({ code: 'bad-ref', themeId, token: tokenName, path: ['themes', themeId, 'tokens', tokenName, 'ref'], message: `Ref target for "${themeId}.${tokenName}" must be a non-empty token name` })]);
	}
	if (tokenName.length === 0) {
		throw new TokenProjectError([issue({ code: 'bad-token-name', themeId, path: ['themes', themeId, 'tokens', ''], message: 'Token name must be non-empty' })]);
	}
	next.themes[themeId].tokens[tokenName] = { ref: target };
	return next;
}

export function withoutToken(project: TokenProject, themeId: string, tokenName: string): TokenProject {
	const next = cloneTokenProject(project);
	if (next.themes[themeId]?.tokens) delete next.themes[themeId].tokens[tokenName];
	return next;
}

export function withThemeParent(project: TokenProject, themeId: string, parent: string | null): TokenProject {
	const next = cloneTokenProject(project);
	if (!next.themes[themeId]) throw new TokenProjectError([issue({ code: 'bad-theme', themeId, path: ['themes', themeId], message: `Cannot set parent of missing theme "${themeId}"` })]);
	if (parent !== null && (typeof parent !== 'string' || parent.length === 0)) {
		throw new TokenProjectError([issue({ code: 'bad-parent', themeId, path: ['themes', themeId, 'parent'], message: `Parent for theme "${themeId}" must be null or a non-empty theme id` })]);
	}
	next.themes[themeId].parent = parent;
	return next;
}

export function withActiveTheme(project: TokenProject, themeId: string): TokenProject {
	const next = cloneTokenProject(project);
	if (!next.themes[themeId]) throw new TokenProjectError([issue({ code: 'bad-active-theme', themeId, path: ['activeTheme'], message: `Cannot activate missing theme "${themeId}"` })]);
	next.activeTheme = themeId;
	return next;
}

export function addTheme(project: TokenProject, themeId: string, parent: string | null = null): TokenProject {
	const next = cloneTokenProject(project);
	if (typeof themeId !== 'string' || themeId.length === 0) {
		throw new TokenProjectError([issue({ code: 'bad-theme-id', path: ['themes', ''], message: 'Theme id must be a non-empty string' })]);
	}
	if (themeId in next.themes) {
		throw new TokenProjectError([issue({ code: 'bad-theme-id', themeId, path: ['themes', themeId], message: `Theme id "${themeId}" already exists` })]);
	}
	if (parent !== null && !next.themes[parent]) {
		throw new TokenProjectError([issue({ code: 'missing-parent', themeId, path: ['themes', themeId, 'parent'], message: `New theme "${themeId}" parent "${parent}" does not exist` })]);
	}
	next.themes[themeId] = { parent, tokens: {} };
	return next;
}
