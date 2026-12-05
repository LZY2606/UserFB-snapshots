import {
  createTheme,
  define,
  html,
  Theme,
  ThemePatch,
  ThemeVariables,
  UpdateFunctionWithMethods,
} from "/types/index";

const base = createTheme({
  "--accent": "red",
  "--space": "4px",
});

const child: Theme = base.fork({ "--space": "12px" });

/* update() returns the same theme type and accepts null overrides. */
const updated: Theme = base.update({ "--accent": "blue" });
const patched: Theme = child.update({ "--space": null });

/* rebase() accepts another theme or null and keeps the theme type. */
const rebased: Theme = child.rebase(base);
child.rebase(null);

const variables: ThemeVariables = { "--accent": "red" };
const patch: ThemePatch = { "--accent": null, "--space": "8px" };
void updated;
void patched;
void rebased;
void variables;
void patch;

// @ts-expect-error - variable names must start with the `--` prefix
createTheme({ accent: "red" });

// @ts-expect-error - values must be non-empty strings
createTheme({ "--accent": 5 });

// @ts-expect-error - initial values cannot be null (use update() instead)
const invalidVariables: ThemeVariables = { "--accent": null };
void invalidVariables;

interface IThemeCard extends HTMLElement {
  title: string;
}

/* A theme is a valid first argument of the template style() helper. */
const template: UpdateFunctionWithMethods<IThemeCard> = html<IThemeCard>`
  <p class="accent">${"accent"}</p>
`.style(base, "p.accent { color: var(--accent); }");

define<IThemeCard>({
  tag: "type-live-theme-card",
  title: "",
  render: () => template,
});
