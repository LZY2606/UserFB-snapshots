/**
 * Menu theme example for DesignToken.setThemeParent.
 *
 * The page (index.html) shows a theme panel containing a menu and a floating
 * property editor. The editor is physically a portal appended to document.body,
 * but its DesignToken theme parent is explicitly set to the panel:
 *
 *   DesignToken.setThemeParent(editor, panel);
 *
 * Theme values (font size, derived title size, accent color) therefore keep
 * coming from the panel that opened the editor, while DesignToken still writes
 * the CSS custom properties onto the editor so the real browser CSS inheritance
 * (which only follows the physical DOM) is overridden correctly.
 *
 * The module is a plain browser ESM routine. It imports the compiler output
 * produced by `node task_support/run.mjs baseline` (see the README in this
 * folder). It also exports mountMenuThemeDemo so the offline DOM harness can
 * exercise the exact same routine.
 */
import { DOM } from "../../.task-build/packages/fast-element/src/index.js";
import { DesignToken } from "../../.task-build/packages/fast-foundation/src/design-token/design-token.js";

/** Body-level theme: the physical CSS inheritance baseline for the portal. */
const BODY_THEME = Object.freeze({
    size: 14,
    accent: "#64748b",
    panelBg: "#f8fafc",
});

/** Panel themes offered by the menu switch. `titleSize` is always size * 2. */
const PANEL_THEMES = Object.freeze({
    compact: { label: "紧凑", size: 12, accent: "#2563eb", panelBg: "#eef2ff" },
    comfortable: { label: "舒适", size: 16, accent: "#0d9488", panelBg: "#ecfdf5" },
    large: { label: "大号", size: 20, accent: "#dc2626", panelBg: "#fef2f2" },
});

/** A local token assignment on one child component of the editor. */
const LOCAL_SIZE = 10;

/**
 * Mounts the menu/portal theme demo into the given document.
 * @param {Document} doc - The document to render into (defaults to global document)
 * @returns {{ setTheme: (id: string) => void, toggleLocalOverride: () => void,
 *             revokeSource: () => void, restoreSource: () => void,
 *             openEditor: () => void, closeEditor: () => void }}
 */
export function mountMenuThemeDemo(doc = globalThis.document) {
    // Theme tokens. `size` is a numeric CSS custom property; `titleSize` is the
    // derived rule (twice the current element's base size) and recomputes per
    // element through whatever theme environment that element resolves in.
    // The neutral default (0) differs from the explicit body theme so the body
    // actually reflects its own custom properties for physical CSS inheritance.
    const size = DesignToken.create("menu-size").withDefault(0);
    const titleSize = DesignToken.create("menu-title-size").withDefault(
        target => size.getValueFor(target) * 2
    );
    const accent = DesignToken.create("menu-accent");
    const panelBg = DesignToken.create("menu-panel-bg");

    // Body owns the physical baseline theme. The portal lives under body in the
    // real DOM, so without the explicit source it would inherit these values.
    size.setValueFor(doc.body, BODY_THEME.size);
    accent.setValueFor(doc.body, BODY_THEME.accent);
    panelBg.setValueFor(doc.body, BODY_THEME.panelBg);

    const panel = doc.getElementById("theme-panel");
    const editor = doc.getElementById("portal-editor");
    const localRow = doc.getElementById("local-row");
    const readout = doc.getElementById("readout");

    const themeLabel = doc.getElementById("panel-theme-label");
    const themeButtons = Array.from(doc.querySelectorAll(".theme-switch [data-theme]"));
    const openButton = doc.getElementById("open-editor");
    const closeButton = doc.getElementById("close-editor");
    const revokeButton = doc.getElementById("revoke-source");
    const restoreButton = doc.getElementById("restore-source");
    const toggleLocalButton = doc.getElementById("toggle-local");

    const roParent = doc.getElementById("ro-parent");
    const roSize = doc.getElementById("ro-size");
    const roTitle = doc.getElementById("ro-title");
    const roAccent = doc.getElementById("ro-accent");
    const roLocalSize = doc.getElementById("ro-local-size");
    const roLocalTitle = doc.getElementById("ro-local-title");
    const accentSwatch = doc.getElementById("accent-swatch");

    // The floating editor is a portal: move the authored node onto <body>.
    doc.body.appendChild(editor);

    let activeThemeId = "comfortable";
    let sourceAttached = true;
    let localOverride = false;

    function currentTheme() {
        return PANEL_THEMES[activeThemeId];
    }

    /** Flushes the queued CSS custom property writes immediately. */
    function flushCSS() {
        DOM.processUpdates();
    }

    /** Reads the actual inline custom property the reflector wrote. */
    function writtenCSS(element, name) {
        const value = element.style.getPropertyValue(name);
        return String(value === undefined || value === null ? "" : value).trim();
    }

    function renderReadout() {
        const theme = currentTheme();
        const editorSize = size.getValueFor(editor);
        const editorTitle = titleSize.getValueFor(editor);
        const editorAccent = accent.getValueFor(editor);
        const localSizeValue = localOverride
            ? size.getValueFor(localRow)
            : editorSize;
        const localTitleValue = titleSize.getValueFor(localRow);

        roParent.textContent = sourceAttached
            ? `#theme-panel（${theme.label}，显式来源）`
            : "真实 composed DOM 父链（body）";
        roSize.textContent = `${editorSize}px`;
        roTitle.textContent = `${editorTitle}px`;
        roAccent.textContent = editorAccent;
        accentSwatch.style.backgroundColor = editorAccent;

        if (localOverride) {
            roLocalSize.textContent = `${LOCAL_SIZE}px（局部）`;
            roLocalTitle.textContent = `${localTitleValue}px`;
            toggleLocalButton.textContent = "清除局部字号覆盖";
        } else {
            roLocalSize.textContent = `未覆盖（继承 ${editorSize}px）`;
            roLocalTitle.textContent = `${localTitleValue}px`;
            toggleLocalButton.textContent = `设置局部字号 ${LOCAL_SIZE}`;
        }

        const portalVars = [
            `--menu-size=${writtenCSS(editor, "--menu-size") || "（继承）"}`,
            `--menu-title-size=${writtenCSS(editor, "--menu-title-size") || "（继承）"}`,
            `--menu-accent=${writtenCSS(editor, "--menu-accent") || "（继承）"}`,
        ].join("  ");
        const localVars = localOverride
            ? `local-row  --menu-size=${writtenCSS(localRow, "--menu-size")}  --menu-title-size=${writtenCSS(
                  localRow,
                  "--menu-title-size"
              )}`
            : "local-row  无局部 token 属性（继承编辑器）";

        readout.textContent = [
            `[关系] setThemeParent(portal-editor, ${
                sourceAttached ? "#theme-panel" : "null -> composed DOM"
            })`,
            `[面板 ${theme.label}] size=${theme.size}  title(×2)=${theme.size * 2}  accent=${theme.accent}`,
            `[编辑器 getValueFor] size=${editorSize}  title=${editorTitle}  accent=${editorAccent}`,
            `[编辑器实际 CSS] ${portalVars}`,
            `[局部组件] size=${localSizeValue}  title=${localTitleValue}`,
            `[局部 CSS] ${localVars}`,
            "",
            "提示：getValueFor 走逻辑主题链；style 上的自定义属性走 CSS 反射，",
            "两者都正确时，portal 在浏览器里才会真正呈现面板主题。",
        ].join("\n");
    }

    function applyPanelTheme(themeId) {
        const theme = PANEL_THEMES[themeId];
        if (!theme) {
            return;
        }

        activeThemeId = themeId;
        themeLabel.textContent = theme.label;

        for (const button of themeButtons) {
            button.classList.toggle("is-active", button.dataset.theme === themeId);
        }

        // Assign the new theme values on the provider panel. The explicit link
        // keeps the portal's derived bindings subscribed to this subtree.
        size.setValueFor(panel, theme.size);
        accent.setValueFor(panel, theme.accent);
        panelBg.setValueFor(panel, theme.panelBg);

        // Re-assert the explicit source (idempotent) so the example stays
        // correct even if the panel node was re-created by a host framework.
        if (sourceAttached) {
            DesignToken.setThemeParent(editor, panel);
        }

        renderReadout();
        flushCSS();
        renderReadout();
    }

    function attachSource() {
        DesignToken.setThemeParent(editor, panel);
        sourceAttached = true;
        revokeButton.disabled = false;
        restoreButton.disabled = true;
        renderReadout();
        flushCSS();
        renderReadout();
    }

    function revokeSource() {
        // null removes the explicit source: resolution and reflection both fall
        // back to the real composed DOM chain (body theme), and portal-only
        // properties written for the override are removed.
        DesignToken.setThemeParent(editor, null);
        sourceAttached = false;
        revokeButton.disabled = true;
        restoreButton.disabled = false;
        renderReadout();
        flushCSS();
        renderReadout();
    }

    function toggleLocalOverride() {
        if (localOverride) {
            size.deleteValueFor(localRow);
            localOverride = false;
        } else {
            size.setValueFor(localRow, LOCAL_SIZE);
            localOverride = true;
        }
        renderReadout();
        flushCSS();
        renderReadout();
    }

    function openEditor() {
        editor.hidden = false;
        renderReadout();
        flushCSS();
    }

    function closeEditor() {
        editor.hidden = true;
    }

    // Subscribe to the derived token for the portal so the readout stays live
    // even when updates originate from provider changes or lifecycle re-binds.
    const refreshSubscriber = { handleChange: () => renderReadout() };
    titleSize.subscribe(refreshSubscriber, editor);
    size.subscribe(refreshSubscriber, editor);
    accent.subscribe(refreshSubscriber, editor);

    themeButtons.forEach(button => {
        button.addEventListener("click", () => applyPanelTheme(button.dataset.theme));
    });
    openButton.addEventListener("click", openEditor);
    closeButton.addEventListener("click", closeEditor);
    revokeButton.addEventListener("click", revokeSource);
    restoreButton.addEventListener("click", attachSource);
    toggleLocalButton.addEventListener("click", toggleLocalOverride);

    // Initial explicit relation + initial theme.
    DesignToken.setThemeParent(editor, panel);
    sourceAttached = true;
    revokeButton.disabled = false;
    restoreButton.disabled = true;
    applyPanelTheme("comfortable");
    openEditor();

    return {
        setTheme: applyPanelTheme,
        toggleLocalOverride,
        revokeSource,
        restoreSource: attachSource,
        openEditor,
        closeEditor,
        tokens: { size, titleSize, accent, panelBg },
        elements: { panel, editor, localRow },
    };
}

// Browser auto-start. In the offline Node harness the same factory is imported
// and driven directly; `window`/globalThis document are provided there.
if (typeof window !== "undefined" && typeof document !== "undefined") {
    globalThis.__menuThemeDemo = mountMenuThemeDemo(document);
}
