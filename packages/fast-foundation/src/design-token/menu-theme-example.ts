/**
 * Menu theme example
 *
 * A menu surface is rendered under `document.body` so that it can escape any
 * clipping or stacking context of the panel that opened it. The menu should
 * nevertheless use the theme (colors, font sizes, spacing tokens) of that panel.
 *
 * `DesignToken.setThemeParent(menu, panel)` establishes the theme relationship:
 *
 *  - Token *values* (including derived values and token aliases) resolve as if
 *    the menu were a child of the panel.
 *  - The menu, and any descendants that inherit through it, emit the CSS custom
 *    properties required to actually override the values it would otherwise
 *    inherit from `body`.
 *
 * The example is written against the FAST Foundation `DesignToken` API and can
 * be embedded in any FAST application. `renderExample()` builds a small,
 * framework-free DOM demonstration suitable for a browser page.
 */

/**
 * Creates the design tokens used by the menu example.
 * @param {typeof import("@microsoft/fast-foundation").DesignToken} DesignToken
 */
export function createMenuTokens(DesignToken) {
    const background = DesignToken.create("menu-background").withDefault("#1f2933");
    const accent = DesignToken.create("menu-accent").withDefault("#3b82f6");
    const fontSize = DesignToken.create("menu-font-size").withDefault(14);
    const padding = DesignToken.create("menu-padding").withDefault(el => {
        // Emphasize menus opened from denser panels.
        return fontSize.getValueFor(el) <= 12 ? 6 : 10;
    });

    return { background, accent, fontSize, padding };
}

/**
 * Attaches a menu element to the document and themes it from the panel that
 * opened it.
 *
 * @param {typeof import("@microsoft/fast-foundation").DesignToken} DesignToken
 * @param {HTMLElement} menu - the menu surface appended under the document body
 * @param {HTMLElement} panel - the panel that opened the menu
 */
export function attachMenuToPanelTheme(DesignToken, menu, panel) {
    if (menu.parentElement !== document.body) {
        document.body.append(menu);
    }

    DesignToken.setThemeParent(menu, panel);
    return menu;
}

/**
 * Detaches a menu, restoring composed DOM inheritance (and removing any CSS
 * custom properties that were written solely for the portal).
 *
 * @param {typeof import("@microsoft/fast-foundation").DesignToken} DesignToken
 * @param {HTMLElement} menu - the menu surface
 */
export function detachMenuTheme(DesignToken, menu) {
    DesignToken.setThemeParent(menu, null);
    return menu;
}

/**
 * Builds a self-contained browser demonstration.
 *
 * The panel lives under the document body with `base` typography set locally.
 * The menu is appended directly to the body (a real portal) and is themed from
 * the panel. When the panel theme changes, the portal's emitted custom
 * properties update immediately; `DOM.processUpdates()` flushes the queued
 * style writes (the FAST runtime does this automatically on the next frame).
 *
 * @param {object} api - the FAST runtime surface: `{DesignToken, DOM}`
 */
export function renderExample({ DesignToken, DOM }) {
    const { background, accent, fontSize, padding } = createMenuTokens(DesignToken);

    // The panel establishes the theme consumed by the menu.
    const panel = document.createElement("section");
    panel.setAttribute("aria-label", "Editor panel");
    panel.style.width = "320px";
    panel.style.padding = "16px";
    panel.style.background = "white";
    panel.style.border = "1px solid #cbd5e1";
    panel.style.borderRadius = "8px";

    background.setValueFor(panel, "#1f2933");
    accent.setValueFor(panel, "#3b82f6");
    fontSize.setValueFor(panel, 16);

    const panelLabel = document.createElement("h2");
    panelLabel.textContent = "Properties";
    panel.append(panelLabel);

    const openButton = document.createElement("button");
    openButton.textContent = "Open menu";
    panel.append(openButton);

    document.body.append(panel);

    // The menu is a portal: physically under body, logically themed by the panel.
    const menu = document.createElement("ul");
    menu.setAttribute("role", "menu");
    menu.style.position = "absolute";
    menu.style.listStyle = "none";
    menu.style.margin = "0";
    menu.style.padding = "8px";
    menu.style.background = "var(--menu-background)";
    menu.style.color = "white";
    menu.style.fontSize = "calc(var(--menu-font-size) * 1px)";
    menu.style.border = "1px solid var(--menu-accent)";
    menu.style.borderRadius = "6px";
    menu.style.boxShadow = "0 12px 32px rgba(0, 0, 0, 0.35)";
    menu.style.insetInlineStart = "0";
    menu.style.insetBlockStart = "0";
    menu.style.transform = "translate(340px, 160px)";
    menu.hidden = true;

    for (const label of ["Cut", "Copy", "Paste", "Delete"]) {
        const item = document.createElement("li");
        item.setAttribute("role", "menuitem");
        item.textContent = label;
        item.style.padding = `${padding.getValueFor(panel)}px`;
        menu.append(item);
    }

    document.body.append(menu);

    // Theme value resolution without moving the menu in the DOM.
    DesignToken.setThemeParent(menu, panel);

    const showMenu = () => {
        menu.hidden = false;
        DOM.processUpdates();
    };
    const hideMenu = () => {
        menu.hidden = true;
        // Reverting the explicit provider restores body-inherited theming.
        DesignToken.setThemeParent(menu, null);
    };

    openButton.addEventListener("click", showMenu);
    menu.addEventListener("keydown", event => {
        if (event.key === "Escape") {
            hideMenu();
        }
    });

    return { panel, menu, tokens: { background, accent, fontSize, padding } };
}
