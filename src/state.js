import { Persistence } from './db';
import Ev from './event';
import { DEFAULT_THEME } from '../core/keyboard/types/Theme';
import AssetStore from './systems/assets';
import { genUniqueName } from '../core/assets';
import { deriveColors } from './color-derivation';
import {
	COLOR_ROLES,
	TokenProjectError,
	createRootTokenProject,
	normalizeHex,
	parseTokenProject,
	resolveTokenProject,
	validateTokenProject
} from '../core/token-project';

let uniqueCounter = 0;
const State = {
	isProjectLoaded: false,
	ev: Ev.makeEventBus(),
	EV_RESET: "reset",
	EV_LOADED: "projectLoaded",
	EV_COMMAND: "command",
	EV_TOKEN_PROJECT: "tokenProjectChanged",
	EV_THEME_SWITCH: "activeThemeChanged",
	EV_TOKEN_DIAGNOSTICS: "tokenDiagnostics",

	execute: executeCommand,
	commands: [],
	redoableCommands: [],

	unique: () => genUniqueName(uniqueCounter++),
	projectUid: null,

	init: initState,

	redo: redo,
	undo: undo,
	canUndo: () => State.commands.length > 1,
	canRedo: () => State.redoableCommands.length > 0,

	isDirty: () => {
		if(!State.isProjectLoaded) return false;
		if(State.commands.length === 0) return false;
		return State.commands[State.commands.length - 1].saved !== true;
	},
	markNonDirty: () => {
		if(!State.isProjectLoaded) return;
		if(State.commands.length === 0) return;

		State.commands.forEach((v) => v.saved = undefined);
		State.commands[State.commands.length - 1].saved = true;
	},

	paste: paste,
	canPaste: () => false,

	newProject: (kind, initializer) => {
		State.ev.emit(State.EV_RESET);
		State.theme = structuredClone(DEFAULT_THEME)
		State.isProjectLoaded = true;
		State.commands = [];
		State.redoableCommands = [];
		State.projectUid = genUniqueName(uniqueCounter++);
		State.tokenProject = undefined;
		State.activeThemeId = undefined;
		State.tokenResolution = undefined;
		State.tokenDiagnostics = [];

		AssetStore.reset();

		if(initializer) initializer();

		if(State.tokenProject === undefined || State.tokenProject === null) {
			migrateFlatThemeToTokenProject();
		} else {
			State.tokenProject = parseTokenProject(State.tokenProject);
			if(!State.activeThemeId || !(State.activeThemeId in State.tokenProject.themes)) {
				State.activeThemeId = State.tokenProject.activeTheme;
			}
			State.tokenProject.activeTheme = State.activeThemeId;
		}

		syncThemeFromTokens();
		State.ev.emit(State.EV_LOADED);
		executeCommand("Load project", () => {}, () => {});
		State.markNonDirty();
	},
	openProject: () => console.log("open project"),
	saveProject: () => Persistence.save(),

	theme: structuredClone(DEFAULT_THEME),

	// Editable token inheritance graph for the loaded project.
	tokenProject: undefined,
	activeThemeId: undefined,
	tokenResolution: undefined,
	tokenDiagnostics: [],

	switchTheme: switchActiveTheme,
	// Re-derive the flat color table from the current graph (e.g. to discard
	// an uncommitted color-picker preview).
	refreshResolvedColors: () => {
		syncThemeFromTokens();
		WorkCanvasRefresh();
	},
	commitTokenEdit: commitTokenEdit,
	setTokenValue: (themeId, token, hex) => commitTokenEdit(`Set color ${token}`, (project) => {
		const normalized = normalizeHex(hex);
		if(normalized === null) {
			return [{code: "bad-color", theme: themeId, token, message: `Invalid color ${JSON.stringify(hex)} (expected #rrggbb or #rrggbbaa)`}];
		}
		project.themes[themeId].tokens[token] = {value: normalized};
		return [];
	}),
	setTokenRef: (themeId, token, ref) => commitTokenEdit(`Set alias ${token} -> ${ref}`, (project) => {
		if(typeof ref !== "string" || ref.trim().length === 0) {
			return [{code: "bad-ref", theme: themeId, token, message: "ref must be a non-empty token name"}];
		}
		project.themes[themeId].tokens[token] = {ref: ref.trim()};
		return [];
	}),
	clearTokenOverride: (themeId, token) => commitTokenEdit(`Clear override ${token}`, (project) => {
		delete project.themes[themeId].tokens[token];
		return [];
	}),
	addToken: (themeId, token) => commitTokenEdit(`Add token ${token}`, (project) => {
		if(typeof token !== "string" || token.trim().length === 0) {
			return [{code: "bad-token-name", theme: themeId, message: "token name must be a non-empty string"}];
		}
		if(token in project.themes[themeId].tokens) {
			return [{code: "bad-token-name", theme: themeId, token, message: `token ${JSON.stringify(token)} already exists in ${JSON.stringify(themeId)}`}];
		}
		project.themes[themeId].tokens[token] = {value: "#000000"};
		return [];
	}),
	setThemeParent: (themeId, parentId) => commitTokenEdit(`Set parent of ${themeId}`, (project) => {
		if(parentId !== null && !(parentId in project.themes)) {
			return [{code: "missing-parent", theme: themeId, message: `parent ${JSON.stringify(parentId)} does not exist`}];
		}
		project.themes[themeId].parent = parentId;
		return [];
	}),
	addTheme: (themeId, parentId = null) => commitTokenEdit(`Add theme ${themeId}`, (project) => {
		if(typeof themeId !== "string" || themeId.trim().length === 0) {
			return [{code: "bad-theme-id", message: "theme id must be a non-empty string"}];
		}
		if(themeId in project.themes) {
			return [{code: "bad-theme-id", theme: themeId, message: `theme ${JSON.stringify(themeId)} already exists`}];
		}
		if(parentId !== null && !(parentId in project.themes)) {
			return [{code: "missing-parent", theme: themeId, message: `parent ${JSON.stringify(parentId)} does not exist`}];
		}
		const tokens = {};
		if(parentId === null) {
			// A root theme must itself define every color role; seed it with
			// the active theme's resolved literals so it stands alone.
			const activeValues = resolveTokenProject(project, project.activeTheme).values;
			for(const role of COLOR_ROLES) {
				tokens[role] = {value: activeValues[role]};
			}
		}
		project.themes[themeId] = {parent: parentId, tokens};
		project.activeTheme = themeId;
		return [];
	}, () => themeId),
	deleteTheme: (themeId) => commitTokenEdit(`Delete theme ${themeId}`, (project) => {
		if(!(themeId in project.themes)) {
			return [{code: "missing-theme", theme: themeId, message: `theme ${JSON.stringify(themeId)} does not exist`}];
		}
		const dependents = Object.keys(project.themes).filter((id) => project.themes[id].parent === themeId);
		if(dependents.length > 0) {
			return [{code: "missing-parent", theme: themeId, message: `cannot delete ${JSON.stringify(themeId)}: child themes still reference it (${dependents.join(", ")})`}];
		}
		delete project.themes[themeId];
		if(project.activeTheme === themeId) {
			project.activeTheme = Object.keys(project.themes)[0];
		}
		return [];
	}, project => project.activeTheme),

	EV_EDITING_ASSET_CHANGE: "editingAssetChange",
	EV_ASSET_EDITED: "assetEdited",
	editingAsset: undefined,
	setCurrentEditingAsset: setCurrentEditingAsset
}

// Old projects have no graph: run the existing built-in derivation pipeline
// first, then snapshot every resulting color as a literal root theme.  No
// attempt is made to reverse-engineer old expressions.
function migrateFlatThemeToTokenProject() {
	const inherited = State.theme.internal?.inheritedColors ?? {};
	const derived = deriveColors(State.theme.colors, inherited);
	const rootId = "root";
	State.tokenProject = createRootTokenProject(derived, rootId, rootId);
	State.activeThemeId = rootId;
	State.theme.internal = State.theme.internal ?? {};
	State.theme.internal.inheritedColors = {};
}

// Resolve the active theme and write the same flat color table that the
// keyboard renderer, Material preview and TOML export all read from.
function syncThemeFromTokens() {
	if(!State.tokenProject) return;

	if(!(State.activeThemeId in State.tokenProject.themes)) {
		State.activeThemeId = State.tokenProject.activeTheme;
	}
	State.tokenProject.activeTheme = State.activeThemeId;

	const result = resolveTokenProject(State.tokenProject, State.activeThemeId);
	State.tokenResolution = result;
	State.tokenDiagnostics = [];

	State.theme.internal = State.theme.internal ?? {};
	State.theme.internal.inheritedColors = State.theme.internal.inheritedColors ?? {};

	for(const role of COLOR_ROLES) {
		State.theme.colors[role] = result.values[role];
	}
}

function switchActiveTheme(themeId) {
	if(!State.tokenProject || !(themeId in State.tokenProject.themes)) return;
	if(themeId === State.activeThemeId) return;

	State.activeThemeId = themeId;
	State.tokenProject.activeTheme = themeId;
	syncThemeFromTokens();
	State.ev.emit(State.EV_THEME_SWITCH, themeId);
	WorkCanvasRefresh();
}

function WorkCanvasRefresh() {
	// Imported lazily to avoid a module cycle (workcanvas imports State).
	globalThis.WorkCanvas?.ev?.emit("refresh", "token project changed");
}

// Apply one graph mutation through the normal command stack.  The candidate
// graph is validated as a whole before anything is committed: an invalid edit
// leaves the current graph, previews and undo stack untouched and returns its
// diagnostics instead.
function commitTokenEdit(name, mutate, selectThemeAfter) {
	if(!State.isProjectLoaded || !State.tokenProject) {
		return {ok: false, errors: [{code: "no-project", message: "No project is loaded"}]};
	}

	const previousProject = structuredClone(State.tokenProject);
	const previousActive = State.activeThemeId;
	const candidate = structuredClone(State.tokenProject);

	let earlyErrors = [];
	try {
		earlyErrors = mutate(candidate) ?? [];
	} catch(e) {
		earlyErrors = [{code: "mutation-failed", message: String(e?.message ?? e)}];
	}

	if(earlyErrors.length === 0) {
		earlyErrors = validateTokenProject(candidate);
	}

	if(earlyErrors.length > 0) {
		State.tokenDiagnostics = earlyErrors;
		State.ev.emit(State.EV_TOKEN_DIAGNOSTICS, earlyErrors);
		return {ok: false, errors: earlyErrors};
	}

	// A no-op edit (same value/parent/override) must not pollute history.
	if(JSON.stringify(candidate) === JSON.stringify(State.tokenProject)) {
		State.tokenDiagnostics = [];
		State.ev.emit(State.EV_TOKEN_DIAGNOSTICS, []);
		return {ok: true, errors: [], noop: true};
	}

	State.tokenDiagnostics = [];
	State.execute(name,
		() => {
			State.tokenProject = candidate;
			if(selectThemeAfter) {
				const wanted = selectThemeAfter(candidate);
				if(wanted && wanted in State.tokenProject.themes) State.activeThemeId = wanted;
			}
			syncThemeFromTokens();
			WorkCanvasRefresh();
		},
		() => {
			State.tokenProject = previousProject;
			State.activeThemeId = previousActive;
			syncThemeFromTokens();
			WorkCanvasRefresh();
		},
		State.EV_TOKEN_PROJECT
	);
	State.ev.emit(State.EV_TOKEN_DIAGNOSTICS, []);
	return {ok: true, errors: []};
}

function setCurrentEditingAsset(fname) {
	if(State.editingAsset === fname) return;

	State.editingAsset = fname;
	State.ev.emit(State.EV_EDITING_ASSET_CHANGE, "set", fname);
}

function executeCommand(name, fwd, bwd, arg) {
	if(!State.isProjectLoaded) {
		alert("No project is loaded. Load a project in File > New project...");
		bwd();
		State.ev.emit(State.EV_COMMAND, name, "backward");
		if(arg) State.ev.emit(arg, "backward");
		return;
	}
	const commandObj = { name, forward: () => {
		fwd();
		State.ev.emit(State.EV_COMMAND, name, "forward");
		if(arg) State.ev.emit(arg, "forward");
	}, backward: () => {
		bwd();
		State.ev.emit(State.EV_COMMAND, name, "backward");
		if(arg) State.ev.emit(arg, "backward");
	}};

	State.redoableCommands = [];
	State.commands.push(commandObj);
	commandObj.forward();
}

function paste() { }

function undo() {
	if(State.commands.length >= 1) {
		const lastCommand = State.commands.pop();
		State.redoableCommands.push(lastCommand);
		lastCommand.backward();
	}
}
function redo() {
	if(State.redoableCommands.length >= 0) {
		const lastCommand = State.redoableCommands.pop();
		State.commands.push(lastCommand);
		lastCommand.forward();
	}
}

function initState() {
	// Here, we may load stuff from indexedDB, localstorage, etc
	setTimeout(() => globalThis.Ui.showWindow(globalThis.AboutWindow), 50);

	window.addEventListener("beforeunload", function(e) {
		let confirmationMessage = "There are unsaved changes in this project. If you leave this page, your changes will be lost.";

		if(State.isDirty()) {
		   (e || window.event).returnValue = confirmationMessage;
			return confirmationMessage;
		}
	})
}

export { TokenProjectError };
export default State;
globalThis.State = State;
