/**
 * Tests for DesignToken.setThemeParent - logical theme inheritance for portal content.
 *
 * Grouped as:
 *  - inheritance: logical theme resolution independent of physical DOM position
 *  - reflection:  CSS custom property output based on the real composed DOM parent
 *  - lifecycle:   provider changes, disconnection/reconnection and re-parenting
 */
import {parseHTML} from "linkedom";

const cssValue = (element, property) =>
    String(element.style.getPropertyValue(property) ?? "");

const cssAbsent = (element, property) =>
    cssValue(element, property).trim() === "" ||
    element.style.getPropertyValue(property) == null;

export function register(test) {
    test("inheritance", "portal resolves provider values and derived tokens", async api => {
        const {DesignToken, DOM, check} = api;
        const body = document.createElement("div");
        document.body.append(body);
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(panel, portal);

        const base = DesignToken.create("tp-base").withDefault(2);
        const double = DesignToken.create("tp-double").withDefault(el => base.getValueFor(el) * 2);

        base.setValueFor(body, 2);
        base.setValueFor(panel, 10);

        DesignToken.setThemeParent(portal, panel);

        check(base.getValueFor(portal) === 10, "portal base from panel");
        check(double.getValueFor(portal) === 20, "portal double from panel");

        // Local override inside the portal wins over the theme provider
        const child = document.createElement("div");
        portal.append(child);
        base.setValueFor(child, 7);
        check(base.getValueFor(child) === 7, "child local base");
        check(double.getValueFor(child) === 14, "child local derived");

        base.deleteValueFor(child);
        check(double.getValueFor(child) === 20, "child restored derived");

        // Provider updates propagate to portal descendants, but a branch with its own local
        // override keeps its own value.
        const override = document.createElement("div");
        portal.append(override);
        base.setValueFor(override, 30);
        base.setValueFor(panel, 12);
        check(base.getValueFor(portal) === 12, "portal follows provider update");
        check(double.getValueFor(portal) === 24, "portal derived follows provider update");
        check(double.getValueFor(child) === 24, "child derived follows provider update");
        check(base.getValueFor(override) === 30, "overriding branch keeps local value");
        check(double.getValueFor(override) === 60, "overriding branch keeps derived value");

        DOM.processUpdates();
        body.remove();
        panel.remove();
        portal.remove();
    });

    test("inheritance", "explicit provider overrides composed DOM and can be removed", async api => {
        const {DesignToken, check} = api;
        const outer = document.createElement("div");
        const provider = document.createElement("div");
        const target = document.createElement("div");
        document.body.append(outer, provider);
        outer.append(target);

        const token = DesignToken.create({
            name: "no-css-token",
            cssCustomPropertyName: null,
        }).withDefault(1);
        token.setValueFor(outer, 3);
        token.setValueFor(provider, 9);

        DesignToken.setThemeParent(target, provider);
        check(token.getValueFor(target) === 9, "explicit provider wins over DOM parent");

        DesignToken.setThemeParent(target, null);
        check(token.getValueFor(target) === 3, "removal restores composed DOM value");

        // Non-CSS token only participates in value resolution
        check(token.appliedTo.length >= 0, "non-css token usable");

        outer.remove();
        provider.remove();
    });

    test("inheritance", "rejects self, cross-document and cyclic providers", async api => {
        const {DesignToken, check} = api;
        const a = document.createElement("div");
        const b = document.createElement("div");
        const c = document.createElement("div");
        document.body.append(a, b, c);

        const token = DesignToken.create("cycle-base").withDefault(1);
        token.setValueFor(b, 5);

        DesignToken.setThemeParent(c, b);
        check(token.getValueFor(c) === 5, "valid chain established");

        let threw = false;
        try {
            DesignToken.setThemeParent(a, a);
        } catch (e) {
            threw = true;
        }
        check(threw, "self provider rejected");
        check(token.getValueFor(a) === 1, "self rejection preserves values");

        // Cross-document provider, built from a second parsed document.
        const otherDoc = parseHTML("<!doctype html><html><body></body></html>").window
            .document;
        const foreign = otherDoc.createElement("div");
        let cross = false;
        try {
            DesignToken.setThemeParent(a, foreign);
        } catch (e) {
            cross = true;
        }
        check(cross, "cross document provider rejected");
        check(token.getValueFor(a) === 1, "cross document rejection preserves values");

        // Try to close the loop b -> c -> b
        threw = false;
        try {
            DesignToken.setThemeParent(b, c);
        } catch (e) {
            threw = true;
        }
        check(threw, "cyclic provider rejected");
        check(token.getValueFor(c) === 5, "cycle rejection preserves original relationship");
        check(token.getValueFor(b) === 5, "cycle rejection preserves provider values");

        // After rejection, updates still flow
        token.setValueFor(b, 6);
        check(token.getValueFor(c) === 6, "updates continue after rejected cycle");

        a.remove();
        b.remove();
        c.remove();
    });

    test("inheritance", "two different providers for sibling portals", async api => {
        const {DesignToken, check} = api;
        const panelA = document.createElement("div");
        const panelB = document.createElement("div");
        const portalA = document.createElement("div");
        const portalB = document.createElement("div");
        document.body.append(panelA, panelB, portalA, portalB);

        const base = DesignToken.create("multi-base").withDefault(1);
        const double = DesignToken.create("multi-double").withDefault(el => base.getValueFor(el) * 2);
        base.setValueFor(panelA, 10);
        base.setValueFor(panelB, 20);

        DesignToken.setThemeParent(portalA, panelA);
        DesignToken.setThemeParent(portalB, panelB);

        check(base.getValueFor(portalA) === 10, "portal A base");
        check(base.getValueFor(portalB) === 20, "portal B base");
        check(double.getValueFor(portalA) === 20, "portal A derived");
        check(double.getValueFor(portalB) === 40, "portal B derived");

        base.setValueFor(panelA, 11);
        check(base.getValueFor(portalB) === 20, "portal B unaffected by A update");
        check(double.getValueFor(portalA) === 22, "portal A derived updated");

        panelA.remove();
        panelB.remove();
        portalA.remove();
        portalB.remove();
    });

    test("inheritance", "providers may themselves have an explicit provider", async api => {
        const {DesignToken, check} = api;
        const root = document.createElement("div");
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(root, panel, portal);

        const base = DesignToken.create("chain-base").withDefault(1);
        const double = DesignToken.create("chain-double").withDefault(el => base.getValueFor(el) * 2);
        base.setValueFor(root, 10);

        // panel is themed by root, portal is themed by panel: chain root -> panel -> portal.
        DesignToken.setThemeParent(panel, root);
        DesignToken.setThemeParent(portal, panel);

        check(base.getValueFor(panel) === 10, "first link resolves");
        check(base.getValueFor(portal) === 10, "chained provider resolves");
        check(double.getValueFor(portal) === 20, "chained derived resolves");

        base.setValueFor(root, 15);
        check(base.getValueFor(portal) === 15, "chained update propagates");
        check(double.getValueFor(portal) === 30, "chained derived update propagates");

        root.remove();
        panel.remove();
        portal.remove();
    });

    test("inheritance", "token aliases follow the element theme environment", async api => {
        const {DesignToken, check} = api;
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(panel, portal);

        const base = DesignToken.create("alias-base").withDefault(1);
        const alias = DesignToken.create({
            name: "alias-alias",
            cssCustomPropertyName: null,
        });
        alias.setValueFor(portal, base);

        base.setValueFor(panel, 10);
        DesignToken.setThemeParent(portal, panel);
        check(alias.getValueFor(portal) === 10, "alias resolves through portal theme");

        base.setValueFor(panel, 12);
        check(alias.getValueFor(portal) === 12, "alias tracks provider updates");

        panel.remove();
        portal.remove();
    });

    test("inheritance", "rejects invalid targets and providers", async api => {
        const {DesignToken, check} = api;
        const a = document.createElement("div");
        document.body.append(a);

        let threw = 0;
        for (const [target, provider] of [
            [a, "not-an-element"],
            [a, {}],
            [null, a],
            ["not-an-element", a],
        ]) {
            try {
                DesignToken.setThemeParent(target, provider);
            } catch (e) {
                threw++;
            }
        }
        check(threw === 4, "invalid arguments rejected");

        const token = DesignToken.create("invalid-base").withDefault(3);
        check(token.getValueFor(a) === 3, "state untouched after invalid calls");

        // Unsetting a relationship that was never set is a no-op.
        DesignToken.setThemeParent(a, null);
        check(token.getValueFor(a) === 3, "unset without prior provider is a no-op");

        a.remove();
    });

    test("inheritance", "derived dependencies switch provider", async api => {
        const {DesignToken, check} = api;
        const p1 = document.createElement("div");
        const p2 = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(p1, p2, portal);

        const base = DesignToken.create("switch-base").withDefault(1);
        const double = DesignToken.create("switch-double").withDefault(el => base.getValueFor(el) * 2);
        base.setValueFor(p1, 10);
        base.setValueFor(p2, 30);

        DesignToken.setThemeParent(portal, p1);
        check(double.getValueFor(portal) === 20, "initial provider derived");

        DesignToken.setThemeParent(portal, p2);
        check(double.getValueFor(portal) === 60, "switched provider derived immediately");

        base.setValueFor(p1, 50);
        check(double.getValueFor(portal) === 60, "old provider no longer drives subtree");

        base.setValueFor(p2, 40);
        check(double.getValueFor(portal) === 80, "new provider drives subtree");

        // Switching between providers with equal values must still re-bind dependencies: an
        // update to the new provider after the switch must drive the subtree, and the old
        // provider must not.
        const p3 = document.createElement("div");
        const p4 = document.createElement("div");
        document.body.append(p3, p4);
        base.setValueFor(p3, 5);
        base.setValueFor(p4, 5);
        DesignToken.setThemeParent(portal, p3);
        check(double.getValueFor(portal) === 10, "equal-value provider switch");
        DesignToken.setThemeParent(portal, p4);
        base.setValueFor(p3, 99);
        check(double.getValueFor(portal) === 10, "old equal-value provider inert");
        base.setValueFor(p4, 7);
        check(double.getValueFor(portal) === 14, "new equal-value provider drives");

        p1.remove();
        p2.remove();
        p3.remove();
        p4.remove();
        portal.remove();
    });

    test("reflection", "portal emits CSS custom properties overriding body", async api => {
        const {DesignToken, DOM, check} = api;
        const body = document.createElement("div");
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(body, panel);
        body.append(portal);

        const base = DesignToken.create("ref-base").withDefault(2);
        const double = DesignToken.create("ref-double").withDefault(el => base.getValueFor(el) * 2);
        base.setValueFor(body, 2);
        base.setValueFor(panel, 10);

        DesignToken.setThemeParent(portal, panel);
        DOM.processUpdates();

        check(base.getValueFor(portal) === 10, "portal base value");
        check(double.getValueFor(portal) === 20, "portal double value");
        check(
            String(portal.style.getPropertyValue("--ref-base")).trim() === "10",
            "portal reflects base css custom property"
        );
        check(
            String(portal.style.getPropertyValue("--ref-double")).trim() === "20",
            "portal reflects double css custom property"
        );

        // The physical body parent would supply 2, so the portal must still emit.
        check(
            String(body.style.getPropertyValue("--ref-base")).trim() === "2",
            "body reflects its own base"
        );

        body.remove();
        panel.remove();
        portal.remove();
    });

    test("reflection", "local override reflects inside portal and is removed on delete", async api => {
        const {DesignToken, DOM, check} = api;
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(panel, portal);
        panel.append(portal);

        const base = DesignToken.create("ov-base").withDefault(1);
        base.setValueFor(panel, 10);
        DesignToken.setThemeParent(portal, panel);

        const child = document.createElement("div");
        portal.append(child);

        base.setValueFor(child, 7);
        DOM.processUpdates();
        check(
            String(child.style.getPropertyValue("--ov-base")).trim() === "7",
            "child reflects local override"
        );

        base.deleteValueFor(child);
        DOM.processUpdates();
        check(
            cssAbsent(child, "--ov-base"),
            "child redundant reflection removed after delete"
        );
        check(base.getValueFor(child) === 10, "child inherits portal value again");

        panel.remove();
        portal.remove();
    });

    test("reflection", "non-CSS tokens never write custom properties", async api => {
        const {DesignToken, DOM, check} = api;
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(panel, portal);
        const token = DesignToken.create({
            name: "plain-token",
            cssCustomPropertyName: null,
        }).withDefault(0);
        token.setValueFor(panel, 4);
        DesignToken.setThemeParent(portal, panel);
        DOM.processUpdates();
        check(token.getValueFor(portal) === 4, "non-css value resolves");
        check(
            cssAbsent(portal, "--plain-token"),
            "non-css token writes no custom property"
        );
        panel.remove();
        portal.remove();
    });

    test("reflection", "descendants emit only when their value differs from portal output", async api => {
        const {DesignToken, DOM, check} = api;
        const body = document.createElement("div");
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(body, panel);
        body.append(portal);

        const base = DesignToken.create("desc-base").withDefault(1);
        base.setValueFor(body, 2);
        base.setValueFor(panel, 10);
        DesignToken.setThemeParent(portal, panel);

        const inherited = document.createElement("div");
        const overridden = document.createElement("div");
        portal.append(inherited, overridden);
        base.setValueFor(overridden, 4);
        DOM.processUpdates();

        // The portal emits 10; a descendant with the same resolved value is redundant.
        check(
            String(portal.style.getPropertyValue("--desc-base")).trim() === "10",
            "portal emits its value"
        );
        check(
            cssAbsent(inherited, "--desc-base"),
            "inheriting descendant does not duplicate portal output"
        );
        // A descendant with a different local value must emit so the browser sees it.
        check(
            String(overridden.style.getPropertyValue("--desc-base")).trim() === "4",
            "overriding descendant emits its own value"
        );

        base.deleteValueFor(overridden);
        DOM.processUpdates();
        check(
            cssAbsent(overridden, "--desc-base"),
            "overriding descendant output removed after delete"
        );

        body.remove();
        panel.remove();
    });

    test("reflection", "physical move clears redundant reflected properties", async api => {
        const {DesignToken, DOM, check} = api;
        const body = document.createElement("div");
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(body, panel);
        body.append(portal);

        const base = DesignToken.create("move-base").withDefault(1);
        base.setValueFor(body, 3);
        base.setValueFor(panel, 6);

        // Portal inherits from the panel but sits physically under body, so it must emit.
        DesignToken.setThemeParent(portal, panel);
        DOM.processUpdates();
        check(base.getValueFor(portal) === 6, "portal inherits provider value");
        check(
            String(portal.style.getPropertyValue("--move-base")).trim() === "6",
            "reflection while physical parent differs"
        );

        // Move under the panel, which already supplies the same value -> redundant.
        DesignToken.notifyDisconnection(portal);
        panel.append(portal);
        DesignToken.notifyConnection(portal);
        DOM.processUpdates();
        check(base.getValueFor(portal) === 6, "value preserved through move");
        check(
            cssAbsent(portal, "--move-base"),
            "redundant reflected property removed after physical move"
        );

        // Move back under body: the portal must again emit the inherited value.
        DesignToken.notifyDisconnection(portal);
        body.append(portal);
        DesignToken.notifyConnection(portal);
        DOM.processUpdates();
        check(
            String(portal.style.getPropertyValue("--move-base")).trim() === "6",
            "reflection restored when physical parent differs again"
        );

        body.remove();
        panel.remove();
    });

    test("reflection", "logical equality does not suppress required portal output", async api => {
        const {DesignToken, DOM, check} = api;
        const page = document.createElement("div");
        const body = document.createElement("div");
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(page, panel);
        body.append(portal);
        page.append(body);

        // The shade element physically surrounding the portal (body) sets a *different*
        // value, while the logical panel value happens to equal a sibling token elsewhere.
        const base = DesignToken.create("same-base").withDefault(1);
        base.setValueFor(page, 2);
        base.setValueFor(body, 2);
        base.setValueFor(panel, 6);

        DesignToken.setThemeParent(portal, panel);
        DOM.processUpdates();

        check(base.getValueFor(portal) === 6, "portal value resolves from panel");
        // Without an ancestor emitting 6, the portal must write its own output even though
        // a naive comparison against the composed DOM chain could see a matching value on
        // an unrelated element.
        check(
            String(portal.style.getPropertyValue("--same-base")).trim() === "6",
            "portal materializes the theme value for its subtree"
        );

        page.remove();
        panel.remove();
    });

    test("reflection", "removing explicit provider removes portal-only styles", async api => {
        const {DesignToken, DOM, check} = api;
        const body = document.createElement("div");
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(body, panel);
        body.append(portal);

        const base = DesignToken.create("unset-base").withDefault(1);
        base.setValueFor(body, 2);
        base.setValueFor(panel, 10);

        DesignToken.setThemeParent(portal, panel);
        DOM.processUpdates();
        check(
            String(portal.style.getPropertyValue("--unset-base")).trim() === "10",
            "portal reflected provider value"
        );

        DesignToken.setThemeParent(portal, null);
        DOM.processUpdates();
        check(base.getValueFor(portal) === 2, "reverted to composed DOM value");
        check(
            cssAbsent(portal, "--unset-base"),
            "portal-only style removed after reverting provider"
        );

        body.remove();
        panel.remove();
        portal.remove();
    });

    test("lifecycle", "ordinary element disconnect and reconnect keeps explicit provider", async api => {
        const {DesignToken, DOM, check} = api;
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(panel);
        const base = DesignToken.create("life-base").withDefault(1);
        const double = DesignToken.create("life-double").withDefault(el => base.getValueFor(el) * 2);
        base.setValueFor(panel, 10);

        DesignToken.setThemeParent(portal, panel);
        check(double.getValueFor(portal) === 20, "value before connection");

        // Connect the portal under body, a different physical location.
        document.body.append(portal);
        DesignToken.notifyConnection(portal);
        DOM.processUpdates();
        check(base.getValueFor(portal) === 10, "value after connection");
        check(
            String(portal.style.getPropertyValue("--life-base")).trim() === "10",
            "reflection after connection"
        );

        // Disconnect and update the provider while detached.
        portal.remove();
        DesignToken.notifyDisconnection(portal);
        base.setValueFor(panel, 12);

        // Reconnect: provider value should be the latest, no duplicate subscriptions.
        document.body.append(portal);
        DesignToken.notifyConnection(portal);
        DOM.processUpdates();
        check(base.getValueFor(portal) === 12, "reconnect reads latest provider value");
        check(double.getValueFor(portal) === 24, "reconnect derived value");
        check(
            String(portal.style.getPropertyValue("--life-base")).trim() === "12",
            "reconnect re-checks CSS output"
        );

        // Updating provider after reconnect drives exactly once.
        let changes = 0;
        double.subscribe({handleChange: () => changes++}, portal);
        base.setValueFor(panel, 14);
        check(double.getValueFor(portal) === 28, "post-reconnect derived update");
        check(changes === 1, "single notification after reconnect");

        panel.remove();
        portal.remove();
    });

    test("lifecycle", "provider can be set while disconnected", async api => {
        const {DesignToken, DOM, check} = api;
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(panel);
        const base = DesignToken.create("detached-base").withDefault(1);
        base.setValueFor(panel, 10);

        // The portal is not connected yet; the API still records the provider.
        DesignToken.setThemeParent(portal, panel);
        check(base.getValueFor(portal) === 10, "provider usable while disconnected");

        document.body.append(portal);
        DesignToken.notifyConnection(portal);
        DOM.processUpdates();
        check(base.getValueFor(portal) === 10, "value after later connection");
        check(
            String(portal.style.getPropertyValue("--detached-base")).trim() === "10",
            "reflection after later connection"
        );

        // Changing the provider while disconnected takes effect after reconnect.
        portal.remove();
        DesignToken.notifyDisconnection(portal);
        const otherPanel = document.createElement("div");
        document.body.append(otherPanel);
        base.setValueFor(otherPanel, 20);
        DesignToken.setThemeParent(portal, otherPanel);

        document.body.append(portal);
        DesignToken.notifyConnection(portal);
        DOM.processUpdates();
        check(base.getValueFor(portal) === 20, "provider set while disconnected applies");
        check(
            String(portal.style.getPropertyValue("--detached-base")).trim() === "20",
            "reflection updated for provider set while disconnected"
        );

        panel.remove();
        otherPanel.remove();
        portal.remove();
    });

    test("lifecycle", "FASTElement lifecycle reuses theme parent mechanism", async api => {
        const {DesignToken, DOM, FASTElement, check} = api;
        class Host extends FASTElement {}
        FASTElement.define(Host, {name: "theme-portal-host"});

        const panel = document.createElement("div");
        document.body.append(panel);
        const base = DesignToken.create("fast-base").withDefault(1);
        const double = DesignToken.create("fast-double").withDefault(el => base.getValueFor(el) * 2);
        const host = document.createElement("theme-portal-host");
        document.body.append(host);
        base.setValueFor(panel, 10);

        DesignToken.setThemeParent(host, panel);
        check(double.getValueFor(host) === 20, "FASTElement logical provider value");
        DOM.processUpdates();

        // The FASTElement reflects the resolved theme into its controller styles.
        const hostSheetValue = () => {
            const shadowRoot = host.shadowRoot;
            if (!shadowRoot) {
                return undefined;
            }
            const style = shadowRoot.querySelector("style");
            const sheet = style && style.sheet;
            if (!sheet) {
                return undefined;
            }
            for (const rule of Array.from(sheet.cssRules)) {
                const value = rule.style.getPropertyValue("--fast-base");
                if (value) {
                    return String(value).trim();
                }
            }
            return undefined;
        };

        // Move the FASTElement away and back; its connected lifecycle must preserve the
        // explicit provider and re-check the CSS output.
        host.remove();
        document.body.append(host);
        DOM.processUpdates();
        check(base.getValueFor(host) === 10, "FASTElement provider survives move");
        check(double.getValueFor(host) === 20, "FASTElement derived survives move");
        check(
            hostSheetValue() === "10",
            "FASTElement re-checks its controller CSS output after a move"
        );

        base.setValueFor(panel, 11);
        check(double.getValueFor(host) === 22, "FASTElement live provider update");

        let changes = 0;
        double.subscribe({handleChange: () => changes++}, host);
        base.setValueFor(panel, 12);
        check(double.getValueFor(host) === 24, "FASTElement post-move update");
        check(changes === 1, "FASTElement single notification");

        host.remove();
        panel.remove();
    });

    test("lifecycle", "disconnection releases upstream subscriptions", async api => {
        const {DesignToken, check} = api;
        const panel = document.createElement("div");
        const portal = document.createElement("div");
        document.body.append(panel, portal);
        const base = DesignToken.create("rel-base").withDefault(1);
        const double = DesignToken.create("rel-double").withDefault(el => base.getValueFor(el) * 2);
        base.setValueFor(panel, 5);

        DesignToken.setThemeParent(portal, panel);
        DesignToken.notifyConnection(portal);
        check(double.getValueFor(portal) === 10, "initial resolved");

        portal.remove();
        DesignToken.notifyDisconnection(portal);
        base.setValueFor(panel, 7);

        // Reconnect and ensure a single set of subscriptions; repeated connections must not
        // stack notifications.
        document.body.append(portal);
        DesignToken.notifyConnection(portal);
        DesignToken.notifyConnection(portal);
        let changes = 0;
        double.subscribe({handleChange: () => changes++}, portal);
        base.setValueFor(panel, 9);
        check(double.getValueFor(portal) === 18, "value after reconnect");
        check(changes === 1, "no duplicate subscriptions after repeated reconnect");

        panel.remove();
        portal.remove();
    });
}
