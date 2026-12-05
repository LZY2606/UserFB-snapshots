import { parseHTML } from "linkedom";

/**
 * Offline DOM test suite for DesignToken.setThemeParent.
 *
 * The harness (task_support/run.mjs) compiles the packages with the bundled
 * TypeScript compiler, provides linkedom as the offline DOM and invokes
 * register(test). Each registered case receives the shared API object:
 *
 *   test(group, name, async ({ DesignToken, DOM, check, document, FASTElement, ... }) => {})
 *
 * The groups are run in the order inheritance -> reflection -> lifecycle and
 * every case must contain at least one check() assertion.
 */
export function register(test) {
    /** Reads a custom property from an element's inline style, normalizing the
     *  empty/undefined values linkedom reports after removeProperty(). */
    function cssVar(element, name) {
        const value = element.style ? element.style.getPropertyValue(name) : "";
        return String(value === undefined || value === null ? "" : value).trim();
    }

    /** Runs fn and returns the thrown error, or null when nothing threw. */
    function thrownError(fn) {
        try {
            fn();
            return null;
        } catch (error) {
            return error;
        }
    }

    /** Creates a body-attached div. */
    function div(document, parent = document.body) {
        const element = document.createElement("div");
        parent.appendChild(element);
        return element;
    }

    /**
     * Builds the canonical portal scene used across the suite:
     *
     *   body  (base = bodyBase, writes the body theme)
     *     panel (base = panelBase, the theme provider)
     *     portal (physically under body, explicitly parented to panel)
     *
     * `base` is a CSS token and `double` is the default derived rule
     * (the current element's base doubled).
     */
    function createScene(document, DesignToken, DOM, prefix, options = {}) {
        const bodyBase = options.bodyBase ?? 2;
        const panelBase = options.panelBase ?? 10;

        const base = DesignToken.create(`${prefix}-base`).withDefault(0);
        const double = DesignToken.create(`${prefix}-double`).withDefault(
            target => base.getValueFor(target) * 2
        );

        const body = document.body;
        base.setValueFor(body, bodyBase);

        const panel = div(document, body);
        panel.setAttribute("data-role", "theme-panel");
        base.setValueFor(panel, panelBase);

        const portal = div(document, body);
        portal.setAttribute("data-role", "portal");
        DesignToken.setThemeParent(portal, panel);

        // Force resolution so derived bindings and CSS reflection are live.
        void base.getValueFor(portal);
        void double.getValueFor(portal);
        DOM.processUpdates();

        return { base, double, body, panel, portal };
    }

    // -------------------------------------------------------------------------
    // inheritance: logical value resolution, local overrides, provider switching
    // -------------------------------------------------------------------------
    test(
        "inheritance",
        "portal reads the panel theme (10/20), local overrides win and deletions restore inheritance",
        async ({ DesignToken, DOM, check, document }) => {
            const { base, double, panel, portal } = createScene(
                document,
                DesignToken,
                DOM,
                "pt-inh-local"
            );

            check(base.getValueFor(portal) === 10, "portal inherits panel base=10");
            check(double.getValueFor(portal) === 20, "portal derived double=20");

            const child = div(document, portal);
            base.setValueFor(child, 7);
            check(base.getValueFor(child) === 7, "local child base=7");
            check(double.getValueFor(child) === 14, "local child double=14");

            base.deleteValueFor(child);
            check(
                base.getValueFor(child) === 10,
                "deleted local base restores portal/panel value 10"
            );
            check(
                double.getValueFor(child) === 20,
                "deleted local double restores 20"
            );

            // The provider itself changes; uncovered descendants follow immediately.
            base.setValueFor(panel, 12);
            check(base.getValueFor(portal) === 12, "portal follows panel base=12");
            check(double.getValueFor(portal) === 24, "portal double follows to 24");
            check(base.getValueFor(child) === 12, "uncovered child follows base=12");
            check(double.getValueFor(child) === 24, "uncovered child follows double=24");

            // A re-added local branch keeps its own values while the rest moves.
            base.setValueFor(child, 7);
            check(base.getValueFor(child) === 7, "re-added local base wins");
            check(double.getValueFor(child) === 14, "re-added local double=14");
            check(base.getValueFor(portal) === 12, "portal unaffected by child override");
            check(double.getValueFor(portal) === 24, "portal double unaffected by child override");

            // Token aliases resolve through the element's new theme environment.
            const alias = DesignToken.create("pt-inh-alias").withDefault(0);
            alias.setValueFor(portal, base);
            check(alias.getValueFor(portal) === 12, "token alias reads current portal base");
            base.setValueFor(panel, 13);
            check(alias.getValueFor(portal) === 13, "token alias follows provider update");

            // Tokens configured without a CSS custom property only participate in
            // value resolution (including derived rules); they never reflect.
            const plain = DesignToken.create({
                name: "pt-inh-plain",
                cssCustomPropertyName: null,
            });
            plain.setValueFor(panel, 5);
            check(plain.getValueFor(portal) === 5, "non-CSS token resolves through the explicit provider");
            const plainDerived = DesignToken.create({
                name: "pt-inh-plain-derived",
                cssCustomPropertyName: null,
            }).withDefault(target => base.getValueFor(target) * 3);
            check(
                plainDerived.getValueFor(portal) === 39,
                "non-CSS derived token computes in the portal theme environment (13*3)"
            );
            DOM.processUpdates();
            check(cssVar(portal, "--pt-inh-plain") === "", "non-CSS token writes no custom property");
            check(
                portal.style.getPropertyValue("--pt-inh-plain-derived") === undefined ||
                    String(portal.style.getPropertyValue("--pt-inh-plain-derived") ?? "").trim() === "",
                "non-CSS derived token writes no custom property"
            );

            DOM.processUpdates();
        }
    );

    test(
        "inheritance",
        "re-specifying the provider moves derived/subscribed tokens and detaches the old provider",
        async ({ DesignToken, DOM, check, document }) => {
            const base = DesignToken.create("pt-switch-base").withDefault(0);
            const double = DesignToken.create("pt-switch-double").withDefault(
                target => base.getValueFor(target) * 2
            );

            base.setValueFor(document.body, 2);

            const panelA = div(document, document.body);
            const panelB = div(document, document.body);
            base.setValueFor(panelA, 10);
            base.setValueFor(panelB, 30);

            const portal = div(document, document.body);
            DesignToken.setThemeParent(portal, panelA);
            check(base.getValueFor(portal) === 10, "initial provider A gives base 10");
            check(double.getValueFor(portal) === 20, "initial provider A gives double 20");

            const records = [];
            const subscriber = {
                handleChange(record) {
                    records.push(record);
                },
            };
            double.subscribe(subscriber, portal);

            // Move the explicit source to the second provider.
            DesignToken.setThemeParent(portal, panelB);
            check(base.getValueFor(portal) === 30, "switched provider B gives base 30");
            check(double.getValueFor(portal) === 60, "switched provider B gives double 60");
            check(records.length >= 1, "subscribed derived token emitted switch records");
            check(
                records.every(record => record.token === double && record.target === portal),
                "switch records target the portal token"
            );

            const recordsAfterSwitch = records.length;

            // The old provider must no longer drive this subtree.
            base.setValueFor(panelA, 99);
            check(base.getValueFor(portal) === 30, "old provider update does not change portal base");
            check(double.getValueFor(portal) === 60, "old provider update does not change portal double");
            check(
                records.length === recordsAfterSwitch,
                "old provider update emits no records for the switched subtree"
            );

            // The new provider still drives the subscribed derived token.
            base.setValueFor(panelB, 18);
            check(base.getValueFor(portal) === 18, "new provider update changes portal base");
            check(double.getValueFor(portal) === 36, "new provider update changes portal double");
            check(records.length > recordsAfterSwitch, "new provider update emits subscriber records");

            DOM.processUpdates();
            check(cssVar(portal, "--pt-switch-base") === "18", "portal CSS base follows new provider");
            check(cssVar(portal, "--pt-switch-double") === "36", "portal CSS double follows new provider");
        }
    );

    test(
        "inheritance",
        "self, cross-document and cyclic providers throw and preserve the original chain",
        async ({ DesignToken, check, document }) => {
            const base = DesignToken.create("pt-cycle-base").withDefault(0);
            const double = DesignToken.create("pt-cycle-double").withDefault(
                target => base.getValueFor(target) * 2
            );

            const a = div(document, document.body);
            const b = div(document, document.body);
            base.setValueFor(b, 7);

            // a has no local value: it inherits through the explicit provider b.
            DesignToken.setThemeParent(a, b);
            check(base.getValueFor(a) === 7, "valid explicit chain a -> b resolves");
            check(double.getValueFor(a) === 14, "valid explicit chain derived value");

            const selfError = thrownError(() => DesignToken.setThemeParent(a, a));
            check(selfError instanceof Error, "self reference throws");

            // Build a cycle b -> a while a -> b already exists.
            const cycleError = thrownError(() => DesignToken.setThemeParent(b, a));
            check(cycleError instanceof Error, "cyclic theme parent throws");
            check(/cycle/i.test(cycleError.message), "cycle error mentions the cycle");

            // Cross-document provider (second offline document).
            const secondDocument = parseHTML(
                "<!doctype html><html><head></head><body></body></html>"
            ).document;
            const foreign = secondDocument.createElement("div");
            const crossError = thrownError(() => DesignToken.setThemeParent(a, foreign));
            check(crossError instanceof Error, "cross-document provider throws");
            const crossReverse = thrownError(() =>
                DesignToken.setThemeParent(foreign, a)
            );
            check(crossReverse instanceof Error, "cross-document target throws");

            // Invalid calls must not have changed the working chain or values.
            check(base.getValueFor(a) === 7, "chain and value preserved after rejected calls");

            // Updates through the original provider continue to drive the subtree.
            base.setValueFor(b, 11);
            check(base.getValueFor(a) === 11, "provider update still reaches a after rejected cycle");
            check(double.getValueFor(a) === 22, "derived value updates after rejected cycle");

            // A repeated valid assignment remains a no-throw refresh.
            DesignToken.setThemeParent(a, b);
            check(base.getValueFor(a) === 11, "re-applying the valid provider works");
        }
    );

    // -------------------------------------------------------------------------
    // reflection: real CSS custom property writes and physical-chain deduplication
    // -------------------------------------------------------------------------
    test(
        "reflection",
        "portal emits overriding CSS properties even though the logical provider matches",
        async ({ DesignToken, DOM, check, document }) => {
            const { base, double, body, panel, portal } = createScene(
                document,
                DesignToken,
                DOM,
                "pt-ref-portal"
            );

            // The physical chain is body (base=2 -> double=4); the logical provider
            // panel supplies 10/20. The portal therefore must write its own vars.
            DOM.processUpdates();
            check(cssVar(body, "--pt-ref-portal-base") === "2", "body writes its base theme");
            check(cssVar(body, "--pt-ref-portal-double") === "4", "body writes its derived theme");
            check(cssVar(panel, "--pt-ref-portal-base") === "10", "panel writes its base theme");
            check(cssVar(panel, "--pt-ref-portal-double") === "20", "panel writes its derived theme");
            check(cssVar(portal, "--pt-ref-portal-base") === "10", "portal CSS base overrides body");
            check(cssVar(portal, "--pt-ref-portal-double") === "20", "portal CSS double overrides body");
            check(
                portal.getAttribute("style").includes("--pt-ref-portal-base:10"),
                "portal style attribute contains the written custom property"
            );

            // A local override on a portal child is reflected on the child itself.
            const child = div(document, portal);
            base.setValueFor(child, 7);
            check(double.getValueFor(child) === 14, "child local derived value");
            DOM.processUpdates();
            check(cssVar(child, "--pt-ref-portal-base") === "7", "child CSS base=7");
            check(cssVar(child, "--pt-ref-portal-double") === "14", "child CSS double=14");
            check(cssVar(portal, "--pt-ref-portal-double") === "20", "portal output unchanged by child override");

            // Removing the local value restores inheritance and removes the
            // redundant child properties instead of leaving stale styles.
            base.deleteValueFor(child);
            check(double.getValueFor(child) === 20, "child value restored to 20");
            DOM.processUpdates();
            check(cssVar(child, "--pt-ref-portal-base") === "", "child redundant base property removed");
            check(cssVar(child, "--pt-ref-portal-double") === "", "child redundant double property removed");
        }
    );

    test(
        "reflection",
        "provider updates rewrite portal CSS while local override branches keep their output",
        async ({ DesignToken, DOM, check, document }) => {
            const scene = createScene(document, DesignToken, DOM, "pt-ref-update");
            const { base, double, panel, portal } = scene;

            const child = div(document, portal);
            base.setValueFor(child, 7);
            DOM.processUpdates();
            check(cssVar(child, "--pt-ref-update-double") === "14", "local branch initially reflects 14");

            base.setValueFor(panel, 12);
            check(base.getValueFor(portal) === 12, "portal value updates to 12");
            check(double.getValueFor(portal) === 24, "portal derived updates to 24");
            DOM.processUpdates();
            check(cssVar(portal, "--pt-ref-update-base") === "12", "portal CSS base rewritten to 12");
            check(cssVar(portal, "--pt-ref-update-double") === "24", "portal CSS double rewritten to 24");
            check(cssVar(child, "--pt-ref-update-base") === "7", "local branch keeps base=7");
            check(cssVar(child, "--pt-ref-update-double") === "14", "local branch keeps double=14");

            // Switch to a second provider; the uncovered portal moves, the local
            // branch still owns its values.
            const panel2 = div(document, document.body);
            base.setValueFor(panel2, 30);
            DesignToken.setThemeParent(portal, panel2);
            DOM.processUpdates();
            check(base.getValueFor(portal) === 30, "portal follows second provider");
            check(double.getValueFor(portal) === 60, "portal double follows second provider");
            check(cssVar(portal, "--pt-ref-update-base") === "30", "portal CSS switches to 30");
            check(cssVar(portal, "--pt-ref-update-double") === "60", "portal CSS switches double to 60");
            check(cssVar(child, "--pt-ref-update-double") === "14", "local override branch still 14");

            // Removing the local override makes the branch inherit the new portal
            // theme and clears its redundant reflected properties.
            base.deleteValueFor(child);
            check(double.getValueFor(child) === 60, "deleted branch restores 60");
            DOM.processUpdates();
            check(cssVar(child, "--pt-ref-update-base") === "", "branch base property cleared");
            check(cssVar(child, "--pt-ref-update-double") === "", "branch double property cleared");
        }
    );

    test(
        "reflection",
        "physical move under the provider removes redundant properties; revoking the source restores the DOM theme",
        async ({ DesignToken, DOM, check, document }) => {
            const { base, double, body, panel, portal } = createScene(
                document,
                DesignToken,
                DOM,
                "pt-ref-move"
            );

            DOM.processUpdates();
            check(cssVar(portal, "--pt-ref-move-base") === "10", "portal initially reflects provider base");
            check(cssVar(portal, "--pt-ref-move-double") === "20", "portal initially reflects provider double");

            // Physically move the portal into its explicit provider, following the
            // ordinary HTMLElement notify convention around the move.
            portal.remove();
            check(DesignToken.notifyDisconnection(portal) === true, "notifyDisconnection accepted");
            panel.appendChild(portal);
            check(DesignToken.notifyConnection(portal) === true, "notifyConnection accepted");
            check(base.getValueFor(portal) === 10, "explicit source survives the move");
            check(double.getValueFor(portal) === 20, "derived value still from provider");
            DOM.processUpdates();

            // The real composed parent (panel) now emits the same values, so the
            // portal's own properties are redundant and must be removed.
            check(cssVar(portal, "--pt-ref-move-base") === "", "redundant portal base property removed");
            check(cssVar(portal, "--pt-ref-move-double") === "", "redundant portal double property removed");
            check(cssVar(panel, "--pt-ref-move-base") === "10", "physical provider still writes base");
            check(cssVar(panel, "--pt-ref-move-double") === "20", "physical provider still writes double");

            // Move back under body: the physical chain only supplies body's 2/4,
            // so portal output must be re-added.
            portal.remove();
            DesignToken.notifyDisconnection(portal);
            body.appendChild(portal);
            DesignToken.notifyConnection(portal);
            DOM.processUpdates();
            check(cssVar(portal, "--pt-ref-move-base") === "10", "portal properties re-added away from provider DOM");
            check(cssVar(portal, "--pt-ref-move-double") === "20", "portal double re-added");

            // Revoke the explicit source: composed inheritance restores body's
            // theme and no portal-only styles may remain.
            DesignToken.setThemeParent(portal, null);
            check(base.getValueFor(portal) === 2, "revoked portal inherits body base=2");
            check(double.getValueFor(portal) === 4, "revoked portal inherits body double=4");
            DOM.processUpdates();
            check(cssVar(portal, "--pt-ref-move-base") === "", "no residual portal base style after revoke");
            check(cssVar(portal, "--pt-ref-move-double") === "", "no residual portal double style after revoke");
            check(cssVar(body, "--pt-ref-move-base") === "2", "body theme CSS remains");
            check(cssVar(body, "--pt-ref-move-double") === "4", "body derived CSS remains");
        }
    );

    // -------------------------------------------------------------------------
    // lifecycle: disconnect/reconnect for plain elements and FASTElement hosts
    // -------------------------------------------------------------------------
    test(
        "lifecycle",
        "plain HTMLElement disconnect/reconnect keeps the explicit source, releases upstream subscriptions and refreshes CSS",
        async ({ DesignToken, DOM, check, document }) => {
            const base = DesignToken.create("pt-life-plain-base").withDefault(0);
            const double = DesignToken.create("pt-life-plain-double").withDefault(
                target => base.getValueFor(target) * 2
            );

            base.setValueFor(document.body, 2);
            const panel = div(document, document.body);
            base.setValueFor(panel, 10);

            const portal = div(document, document.body);
            DesignToken.setThemeParent(portal, panel);
            check(base.getValueFor(portal) === 10, "portal themed before disconnect");
            check(double.getValueFor(portal) === 20, "double before disconnect");
            DOM.processUpdates();
            check(cssVar(portal, "--pt-life-plain-double") === "20", "CSS written before disconnect");

            // First disconnect/reconnect cycle establishes the lifecycle path.
            portal.remove();
            check(DesignToken.notifyDisconnection(portal) === true, "disconnect notification");

            // Provider stays connected and changes while the portal is detached;
            // the detached subtree has released its upstream subscriptions.
            base.setValueFor(panel, 15);

            document.body.appendChild(portal);
            check(DesignToken.notifyConnection(portal) === true, "connection notification");
            check(base.getValueFor(portal) === 15, "reconnected portal uses latest provider base");
            check(double.getValueFor(portal) === 30, "reconnected portal uses latest derived value");
            DOM.processUpdates();
            check(cssVar(portal, "--pt-life-plain-base") === "15", "CSS base refreshed after reconnect");
            check(cssVar(portal, "--pt-life-plain-double") === "30", "CSS double refreshed after reconnect");

            // Count delivered change records across a second cycle to guard against
            // duplicate subscriptions/observers being recreated on reconnect.
            let changeRecords = 0;
            const counter = {
                handleChange() {
                    changeRecords++;
                },
            };
            double.subscribe(counter, portal);

            portal.remove();
            DesignToken.notifyDisconnection(portal);
            base.setValueFor(panel, 22);
            document.body.appendChild(portal);
            DesignToken.notifyConnection(portal);
            DOM.processUpdates();
            check(base.getValueFor(portal) === 22, "second reconnect reads provider base=22");
            check(double.getValueFor(portal) === 44, "second reconnect reads double=44");
            check(cssVar(portal, "--pt-life-plain-double") === "44", "CSS refreshed to 44 after second reconnect");

            const recordsBeforeUpdate = changeRecords;
            base.setValueFor(panel, 24);
            check(base.getValueFor(portal) === 24, "post-reconnect provider update reaches portal");
            check(double.getValueFor(portal) === 48, "post-reconnect derived value=48");
            DOM.processUpdates();
            check(cssVar(portal, "--pt-life-plain-double") === "48", "CSS updated to 48");
            check(
                changeRecords - recordsBeforeUpdate === 1,
                "exactly one change record delivered per provider update (no duplicate subscriptions)"
            );

            portal.remove();
            DesignToken.notifyDisconnection(portal);
        }
    );

    test(
        "lifecycle",
        "FASTElement host connects and disconnects through the same DesignTokenNode mechanism",
        async ({ DesignToken, DOM, check, document, FASTElement }) => {
            const base = DesignToken.create("pt-life-fast-base").withDefault(0);
            const double = DesignToken.create("pt-life-fast-double").withDefault(
                target => base.getValueFor(target) * 2
            );

            class PortalMenuHost extends FASTElement {}
            FASTElement.define(PortalMenuHost, { name: "portal-test-fast-host" });

            const host = document.createElement("portal-test-fast-host");
            document.body.appendChild(host);
            check(host.shadowRoot !== null, "FASTElement has a shadow root");

            const panel = div(document, document.body);
            base.setValueFor(panel, 10);

            // The node is added as a FAST controller behavior and binds through
            // the controller's connected lifecycle; the explicit source is set
            // through the same API.
            DesignToken.setThemeParent(host, panel);
            check(base.getValueFor(host) === 10, "FAST host reads panel base=10");
            check(double.getValueFor(host) === 20, "FAST host derived double=20");
            DOM.processUpdates();

            const hostSheetRules = () =>
                Array.from(host.shadowRoot?.querySelector("style")?.sheet?.cssRules ?? []);
            const ruleHas = (rules, name, value) =>
                rules.some(rule => String(rule.style?.getPropertyValue(name) ?? "").trim() === value);

            let rules = hostSheetRules();
            check(rules.length > 0, "FAST host shadow stylesheet has rules");
            check(ruleHas(rules, "--pt-life-fast-base", "10"), "FAST host :host reflects base=10");
            check(ruleHas(rules, "--pt-life-fast-double", "20"), "FAST host :host reflects double=20");

            // Platform-driven disconnection (no manual notify calls for FAST).
            host.remove();
            check(host.isConnected === false, "FAST host disconnected");

            // Provider stays connected and advances while the host is detached.
            base.setValueFor(panel, 14);

            // Platform-driven reconnection re-runs the DesignTokenNode behavior.
            document.body.appendChild(host);
            check(host.isConnected === true, "FAST host reconnected");
            check(base.getValueFor(host) === 14, "FAST host uses latest provider base after reconnect");
            check(double.getValueFor(host) === 28, "FAST host derived value=28 after reconnect");
            DOM.processUpdates();

            rules = hostSheetRules();
            check(ruleHas(rules, "--pt-life-fast-base", "14"), "FAST host :host reflects refreshed base=14");
            check(ruleHas(rules, "--pt-life-fast-double", "28"), "FAST host :host reflects refreshed double=28");

            // The explicit relation still resolves through the provider after a
            // further provider change following reconnect.
            base.setValueFor(panel, 16);
            check(double.getValueFor(host) === 32, "FAST host follows post-reconnect provider update");
            DOM.processUpdates();
            rules = hostSheetRules();
            check(ruleHas(rules, "--pt-life-fast-double", "32"), "FAST host CSS reaches 32");

            host.remove();
        }
    );
}
