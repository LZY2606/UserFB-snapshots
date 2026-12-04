import State from "./state";
import Ui from "./ui";
import { makeToml } from "./systems/maketoml";
import { buildSyncedTokenProject } from "./tokencommit";

function main() {
	State.init();
	Ui.init();
}

// Used by the automated tests to inspect what an export would contain
// through the same code paths the export button uses.
globalThis.ThemeTestHooks = { makeToml, buildSyncedTokenProject };

window.addEventListener('DOMContentLoaded', main);
