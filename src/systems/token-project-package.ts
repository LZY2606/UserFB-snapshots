// ZIP package handling for the editable token graph.
//
// A package with theme-project.json carries the full unexpanded graph plus
// the existing flat theme.txt.  The graph is the editing source of truth; on
// import every resolved color role is cross-checked against theme.txt and a
// mismatch rejects the whole package.  Packages without the JSON entry keep
// using the legacy importToml path unchanged.

import { UZIP } from "../../core/vendor/UZIP";
import { importToml } from "../../core/toml";
import {
	COLOR_ROLES,
	TokenProjectError,
	normalizeHex,
	parseTokenProject,
	resolveTokenProject
} from "../../core/token-project";
import type { TokenProject } from "../../core/token-project";

export const TOKEN_PROJECT_ENTRY = "theme-project.json";

export function serializeTokenProject(project: TokenProject): Uint8Array {
	return new TextEncoder().encode(JSON.stringify(project, null, 2));
}

export type ThemePackageImport = {
	newTheme: any;
	newStore: { [key: string]: [any, any, Blob] };
	tokenProject?: TokenProject;
};

export function importThemePackage(file: ArrayBuffer, allowErrors = true): ThemePackageImport {
	if(file === undefined) throw new Error("Undefined file!");

	const entries = (UZIP as any).parse(file);
	const graphBytes = entries[TOKEN_PROJECT_ENTRY];

	// Legacy package: keep the original import path exactly.
	if(!graphBytes) {
		return {...importToml(file, allowErrors), tokenProject: undefined};
	}

	const tokenProject = parseTokenProject(new TextDecoder("utf-8").decode(graphBytes));
	const flat = importToml(file, allowErrors);

	const resolved = resolveTokenProject(tokenProject, tokenProject.activeTheme);
	const mismatches: string[] = [];
	for(const role of COLOR_ROLES) {
		const graphColor = normalizeHex(resolved.values[role]);
		const flatColor = normalizeHex(flat.newTheme.colors[role]);
		if(graphColor !== flatColor) {
			mismatches.push(`${role}: graph=${graphColor} theme.txt=${flatColor}`);
		}
	}

	if(mismatches.length > 0) {
		throw new TokenProjectError([{
			code: "zip-mismatch",
			theme: tokenProject.activeTheme,
			message: `Rejected package: theme.txt does not match ${TOKEN_PROJECT_ENTRY} for ${mismatches.length} color role(s) — ${mismatches.join("; ")}`
		}]);
	}

	flat.newTheme.internal = flat.newTheme.internal ?? {};
	flat.newTheme.internal.inheritedColors = {};

	return {...flat, tokenProject};
}

(globalThis as any).TokenProjectPackage = {
	importThemePackage,
	serializeTokenProject,
	TOKEN_PROJECT_ENTRY
};
