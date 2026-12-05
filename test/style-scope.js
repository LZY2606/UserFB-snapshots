import {
    createStyleScope,
    css as legacyCss,
    keyframes as legacyKeyframes,
    styled as legacyStyled,
    setup
} from '../src/index.js';

/**
 * Browser-run test for createStyleScope. Executed by task_support/run.mjs
 * inside real Chrome with `check.equal/ok/deepEqual`. It reads both computed
 * style and the actual CSS rules (CSSOM + sheet text) and covers:
 *  - dynamic property rounds replacing rules without accumulation
 *  - shared rules / keyframes with reference-counted last-owner release
 *  - equal-specificity ordering, stability across re-render/extra owners and
 *    re-entry after full exit
 *  - throwing interpolation / style functions with retry
 *  - A's render synchronously committing B's render before A fails
 *  - two independent shadow roots plus preservation of external and legacy
 *    css content
 *  - the original css/styled comparison path, theme hook, prefixer and
 *    styled inheritance
 *  - API guards: synchronous return, thenable TypeError, nested render and
 *    dispose-in-render rejection, dispose idempotency and post-dispose errors
 */

const RGB = {
    red: 'rgb(255, 0, 0)',
    blue: 'rgb(0, 0, 255)',
    green: 'rgb(0, 128, 0)',
    orange: 'rgb(255, 165, 0)',
    black: 'rgb(0, 0, 0)',
    navy: 'rgb(0, 0, 128)',
    purple: 'rgb(128, 0, 128)',
    teal: 'rgb(0, 128, 128)',
    indigo: 'rgb(75, 0, 130)',
    crimson: 'rgb(220, 20, 60)',
    orchid: 'rgb(218, 112, 214)',
    lime: 'rgb(0, 255, 0)'
};

// A tiny prefixer used to prove scope rules travel through the configured
// compile/prefixer chain (the real prefixer addon pulls a bare specifier that
// the task's static server does not map, so the hook itself is exercised).
const testPrefixer = (key, value) => {
    if (key === 'backdrop-filter') {
        return `-webkit-backdrop-filter:${value};backdrop-filter:${value};`;
    }
    return `${key}:${value};`;
};

// DOM pragma with the same tag/prop handling as task_support/baseline.js:
// function tags are invoked synchronously (so styled inheritance nests inside
// one render round), string tags become real elements.
const h = (tag, props) => {
    if (typeof tag === 'function') return tag(props);
    const el = document.createElement(tag);
    for (const [key, value] of Object.entries(props || {})) {
        if (key === 'children') el.textContent = value == null ? '' : String(value);
        else if (key === 'className') el.className = value;
        else if (key === 'theme' || key === 'ref') continue;
        else el.setAttribute(key, value);
    }
    return el;
};

function expectThrow(check, fn, Ctor, label) {
    let thrown;
    try {
        fn();
    } catch (error) {
        thrown = error;
    }
    check.ok(thrown, `${label}: expected a throw`);
    if (Ctor) {
        check.ok(thrown instanceof Ctor, `${label}: expected ${Ctor.name}, got ${thrown && thrown.constructor && thrown.constructor.name}`);
    }
    return thrown;
}

function scopeStyle(root) {
    return root.querySelector('#_goober_scope');
}

function scopeRules(root) {
    const style = scopeStyle(root);
    return style && style.sheet ? Array.from(style.sheet.cssRules) : [];
}

function findScopeRule(root, selectorText) {
    return scopeRules(root).find((rule) => rule.selectorText === selectorText);
}

function findScopeKeyframes(root, name) {
    return scopeRules(root).find((rule) => rule.name === name && !rule.selectorText);
}

function styleRuleIndex(root, className) {
    return scopeRules(root)
        .filter((rule) => rule.selectorText)
        .findIndex((rule) => rule.selectorText === '.' + className);
}

function countSelectorAcrossAllStyles(root, selectorText) {
    let count = 0;
    for (const style of root.querySelectorAll('style')) {
        if (!style.sheet) continue;
        for (const rule of style.sheet.cssRules) {
            if (rule.selectorText === selectorText) count++;
        }
    }
    return count;
}

function attachShadowHost(parent) {
    const host = document.createElement('div');
    parent.appendChild(host);
    return { host, root: host.attachShadow({ mode: 'open' }) };
}

export async function run(check) {
    // Theme hook for the legacy/scope styled theme checks; prefixer installed
    // once so every compile (scope and legacy) runs through parse.p.
    setup(h, testPrefixer, () => ({ color: 'blue' }));

    const fixture = document.createElement('div');
    fixture.id = 'style-scope-test-fixture';
    document.body.appendChild(fixture);

    const trackedScopes = [];
    const track = (scope) => {
        trackedScopes.push(scope);
        return scope;
    };

    try {
        // ------------------------------------------------------------------
        // 1. API surface, synchronous return value and guard rails
        // ------------------------------------------------------------------
        const guard = track(createStyleScope(document));
        check.equal(typeof guard.css, 'function', 'scope.css is a function');
        check.equal(typeof guard.keyframes, 'function', 'scope.keyframes is a function');
        check.equal(typeof guard.styled, 'function', 'scope.styled is a function');
        check.equal(typeof guard.render, 'function', 'scope.render is a function');
        check.equal(typeof guard.dispose, 'function', 'scope.dispose is a function');

        check.equal(guard.render(() => 42), 42, 'render returns the fn return value');

        expectThrow(check, () => guard.css({ color: 'red' }), Error, 'scope.css outside render');
        expectThrow(check, () => guard.keyframes({ from: { opacity: 0 } }), Error, 'scope.keyframes outside render');

        let nestedError;
        guard.render(() => {
            try {
                guard.render(() => {});
            } catch (error) {
                nestedError = error;
            }
            return 'outer-ok';
        });
        check.ok(nestedError instanceof Error, 'nested same-scope render throws before state change');
        check.equal(guard.render(() => 'still-usable'), 'still-usable', 'scope usable after caught nested render');

        expectThrow(
            check,
            () => guard.render(() => guard.render(() => {})),
            Error,
            'uncaught nested render propagates'
        );
        check.equal(guard.render(() => 'usable-again'), 'usable-again', 'scope usable after failed nested render');

        let disposeDuringRenderError;
        const disposeInsideResult = guard.render(() => {
            try {
                guard.dispose();
            } catch (error) {
                disposeDuringRenderError = error;
            }
            return guard.css({ color: 'black' });
        });
        check.ok(disposeDuringRenderError instanceof Error, 'dispose inside render throws');
        check.equal(typeof disposeInsideResult, 'string', 'render still returns the generated class');
        // The refused dispose must not have released the scope.
        check.equal(typeof guard.render(() => guard.css({ color: 'black' })), 'string', 'scope alive after refused dispose');

        guard.dispose();
        guard.dispose(); // idempotent
        expectThrow(check, () => guard.render(() => {}), Error, 'render after dispose');
        expectThrow(check, () => guard.css({}), Error, 'css after dispose');
        expectThrow(check, () => guard.keyframes({}), Error, 'keyframes after dispose');
        expectThrow(check, () => guard.styled('div'), Error, 'styled after dispose');

        // ------------------------------------------------------------------
        // 2. Dynamic rounds replace rules; nothing accumulates
        //    (strict single-sheet count inside a dedicated shadow root)
        // ------------------------------------------------------------------
        const dyn = attachShadowHost(fixture);
        const dynScope = track(createStyleScope(dyn.root));
        const dynEl = document.createElement('p');
        dyn.root.appendChild(dynEl);

        const dynamicColors = ['red', 'blue', 'orange', 'crimson', 'teal'];
        let previousClass = null;
        for (const color of dynamicColors) {
            let cls;
            dynScope.render(() => {
                cls = dynScope.css({ color });
            });
            dynEl.className = cls;
            check.equal(getComputedStyle(dynEl).color, RGB[color], `dynamic color ${color} computed`);

            const rules = scopeRules(dyn.root).filter((rule) => rule.selectorText);
            check.equal(rules.length, 1, `exactly one style rule after ${color} round`);
            check.ok(findScopeRule(dyn.root, '.' + cls), `current ${color} rule present`);
            if (previousClass) {
                check.ok(
                    !findScopeRule(dyn.root, '.' + previousClass),
                    `previous dynamic rule ${previousClass} removed`
                );
            }
            // Same content generated twice in one round is held once.
            let dupClass;
            dynScope.render(() => {
                const first = dynScope.css({ color });
                const second = dynScope.css({ color });
                check.equal(first, second, 'same round duplicate yields same stable class');
                dupClass = first;
            });
            check.equal(scopeRules(dyn.root).filter((r) => r.selectorText).length, 1, 'duplicate generation does not add a rule');
            check.equal(dupClass, cls, 'deduped class matches round class');
            previousClass = cls;
        }
        check.ok(scopeStyle(dyn.root).textContent.includes('.go'), 'dynamic sheet text contains goober rules');
        check.equal(scopeRules(dyn.root).filter((r) => r.selectorText).length, 1, 'final dynamic sheet has one rule');

        // ------------------------------------------------------------------
        // 3. Shared rules + keyframes: one physical copy, last owner release
        // ------------------------------------------------------------------
        const shareA = track(createStyleScope(document));
        const shareB = track(createStyleScope(document));

        let sharedColorA, sharedColorB;
        shareA.render(() => {
            sharedColorA = shareA.css({ color: 'teal' });
        });
        shareB.render(() => {
            sharedColorB = shareB.css({ color: 'teal' });
        });
        check.equal(sharedColorA, sharedColorB, 'identical content shares the stable class name');
        check.equal(
            countSelectorAcrossAllStyles(document, '.' + sharedColorA),
            1,
            'shared class has exactly one physical rule in the document'
        );

        const sharedElA = document.createElement('p');
        sharedElA.className = sharedColorA;
        fixture.appendChild(sharedElA);
        const sharedElB = document.createElement('p');
        sharedElB.className = sharedColorB;
        fixture.appendChild(sharedElB);
        check.equal(getComputedStyle(sharedElA).color, RGB.teal, 'shared rule styles scope A element');
        check.equal(getComputedStyle(sharedElB).color, RGB.teal, 'shared rule styles scope B element');

        // Both groups extend their rounds with the SAME keyframes body (so the
        // animation name is shared) but each keeps its OWN animation class
        // (different duration) plus an A-only rule, so ownership release is
        // observable per rule. Every round re-generates the shared teal rule
        // because render replaces the scope's whole ownership set.
        let sharedKfA, sharedKfB, animClsA, animClsB, aOnlyCls;
        shareA.render(() => {
            sharedColorA = shareA.css({ color: 'teal' });
            sharedKfA = shareA.keyframes({ from: { opacity: 0 }, to: { opacity: 1 } });
            animClsA = shareA.css({ animation: `${sharedKfA} 2s ease-in-out` });
            aOnlyCls = shareA.css({ color: 'red', padding: '1px' });
        });
        shareB.render(() => {
            sharedColorB = shareB.css({ color: 'teal' });
            sharedKfB = shareB.keyframes({ from: { opacity: 0 }, to: { opacity: 1 } });
            animClsB = shareB.css({ animation: `${sharedKfB} 1s linear` });
        });
        check.equal(sharedKfA, sharedKfB, 'identical keyframes share the stable animation name');
        check.ok(animClsA !== animClsB, 'different animation shorthands get distinct class ids');
        check.ok(findScopeKeyframes(document, sharedKfA), 'shared keyframes rule exists once');
        check.equal(
            scopeRules(document).filter((rule) => rule.name === sharedKfA).length,
            1,
            'shared keyframes physical rule is unique'
        );
        check.equal(
            countSelectorAcrossAllStyles(document, '.' + animClsA),
            1,
            'A animation class has one physical rule'
        );

        const animElB = document.createElement('i');
        animElB.className = animClsB;
        fixture.appendChild(animElB);
        const animElA = document.createElement('i');
        animElA.className = animClsA;
        fixture.appendChild(animElA);
        check.equal(getComputedStyle(animElB).animationName, sharedKfB, 'shared animation applies to B element');
        check.equal(getComputedStyle(animElA).animationName, sharedKfA, 'shared animation applies to A element');

        // A moves to a round that only keeps the shared color rule. Its
        // keyframes ownership is released but B still holds the keyframes;
        // A-only rules (its animation class and aOnlyCls) have no other owner.
        shareA.render(() => {
            sharedColorA = shareA.css({ color: 'teal' });
        });
        check.ok(findScopeKeyframes(document, sharedKfA), 'keyframes survive while B still owns it');
        check.ok(findScopeRule(document, '.' + animClsB), 'B animation class survives');
        check.equal(getComputedStyle(animElB).animationName, sharedKfB, 'B animation still running after A drops it');
        check.ok(!findScopeRule(document, '.' + animClsA), 'A-only animation class removed with A ownership');
        check.ok(!findScopeRule(document, '.' + aOnlyCls), 'A-only color rule removed with A ownership');
        check.ok(findScopeRule(document, '.' + sharedColorA), 'shared color rule survives A re-render');
        check.equal(getComputedStyle(animElA).animationName, 'none', 'A animation stops once its class rule is gone');

        // B also drops the keyframes and its animation class.
        shareB.render(() => {
            sharedColorB = shareB.css({ color: 'teal' });
        });
        check.ok(!findScopeKeyframes(document, sharedKfA), 'keyframes removed after last owner leaves');
        check.ok(!findScopeRule(document, '.' + animClsB), 'B animation class removed after B round drops it');
        check.equal(getComputedStyle(animElB).animationName, 'none', 'dropped animation no longer applies');
        check.ok(findScopeRule(document, '.' + sharedColorA), 'shared color rule still held by A and B');

        // Dispose A: B keeps the shared color rule.
        shareA.dispose();
        check.ok(findScopeRule(document, '.' + sharedColorB), 'shared rule survives one owner dispose');
        check.equal(getComputedStyle(sharedElB).color, RGB.teal, 'B element keeps shared style after A dispose');
        shareA.dispose(); // idempotent

        // Dispose B: last owner leaves -> rule removed.
        shareB.dispose();
        check.ok(!findScopeRule(document, '.' + sharedColorA), 'shared rule removed after last owner disposes');
        check.ok(!scopeStyle(document), 'document scope sheet detached when empty');

        // ------------------------------------------------------------------
        // 4. Equal-specificity order: stable first-entry order, re-entry moves
        // ------------------------------------------------------------------
        const orderRoot = attachShadowHost(fixture);
        const orderScope = track(createStyleScope(orderRoot.root));

        let orderA, orderB;
        orderScope.render(() => {
            orderA = orderScope.css({ color: 'red' });
            orderB = orderScope.css({ color: 'blue' });
        });
        const orderEl = document.createElement('span');
        orderEl.className = `${orderA} ${orderB}`;
        orderRoot.root.appendChild(orderEl);
        check.equal(getComputedStyle(orderEl).color, RGB.blue, 'later equal-specificity rule wins initially');
        const idxA1 = styleRuleIndex(orderRoot.root, orderA);
        const idxB1 = styleRuleIndex(orderRoot.root, orderB);
        check.ok(idxA1 !== -1 && idxB1 !== -1 && idxA1 < idxB1, 'first-entry order A before B in CSS rules');

        // Re-render the same set: identifiers and positions stable.
        orderScope.render(() => {
            check.equal(orderScope.css({ color: 'red' }), orderA, 'stable A id on re-render');
            check.equal(orderScope.css({ color: 'blue' }), orderB, 'stable B id on re-render');
        });
        check.equal(styleRuleIndex(orderRoot.root, orderA), idxA1, 'A position stable across re-render');
        check.equal(styleRuleIndex(orderRoot.root, orderB), idxB1, 'B position stable across re-render');
        check.equal(getComputedStyle(orderEl).color, RGB.blue, 'tie outcome unchanged after re-render');

        // A second owner of the same target/content must not reorder.
        const orderOwner2 = track(createStyleScope(orderRoot.root));
        orderOwner2.render(() => {
            orderOwner2.css({ color: 'red' });
            orderOwner2.css({ color: 'blue' });
        });
        check.equal(styleRuleIndex(orderRoot.root, orderA), idxA1, 'A position stable with extra owner');
        check.equal(styleRuleIndex(orderRoot.root, orderB), idxB1, 'B position stable with extra owner');
        check.equal(getComputedStyle(orderEl).color, RGB.blue, 'tie outcome unchanged with extra owner');

        // The primary scope drops A; owner2 still keeps both, so A survives.
        orderScope.render(() => {
            orderB = orderScope.css({ color: 'blue' });
        });
        check.ok(findScopeRule(orderRoot.root, '.' + orderA), 'A survives while second owner holds it');

        // Last owner of A (and B for owner2) leaves owner2; order collapses to B.
        orderOwner2.dispose();
        check.ok(!findScopeRule(orderRoot.root, '.' + orderA), 'A removed after its last owner leaves');
        check.ok(findScopeRule(orderRoot.root, '.' + orderB), 'B remains owned by orderScope');
        check.equal(styleRuleIndex(orderRoot.root, orderB), 0, 'surviving B keeps its relative slot');

        // A re-enters as a brand new rule -> appended after B -> tie flips.
        orderScope.render(() => {
            orderA = orderScope.css({ color: 'red' });
            orderB = orderScope.css({ color: 'blue' });
        });
        const idxA2 = styleRuleIndex(orderRoot.root, orderA);
        const idxB2 = styleRuleIndex(orderRoot.root, orderB);
        check.ok(idxB2 < idxA2, 're-entered A is appended after surviving B');
        orderEl.className = `${orderA} ${orderB}`;
        check.equal(getComputedStyle(orderEl).color, RGB.red, 're-entered later rule now wins the tie');

        // ------------------------------------------------------------------
        // 5. Throwing interpolation / style fn: original error, rollback, retry
        // ------------------------------------------------------------------
        const failRoot = attachShadowHost(fixture);
        const failScope = track(createStyleScope(failRoot.root));
        const failEl = document.createElement('p');
        failRoot.root.appendChild(failEl);

        const greenCls = failScope.render(() => failScope.css({ color: 'green' }));
        failEl.className = greenCls;
        check.equal(getComputedStyle(failEl).color, RGB.green, 'baseline green round committed');

        const interpolationBoom = new Error('interpolation boom');
        let purpleCls;
        const caughtInterpolation = expectThrow(
            check,
            () =>
                failScope.render(() => {
                    purpleCls = failScope.css({ color: 'purple' });
                    failScope.css`color: ${() => {
                        throw interpolationBoom;
                    }};`;
                }),
            Error,
            'throwing interpolation aborts render'
        );
        check.equal(caughtInterpolation, interpolationBoom, 'original interpolation error thrown as-is');
        check.ok(findScopeRule(failRoot.root, '.' + greenCls), 'previous round rule retained after failure');
        check.ok(purpleCls && !findScopeRule(failRoot.root, '.' + purpleCls), 'failed round unique rule never entered page');
        check.equal(
            scopeRules(failRoot.root).filter((rule) => rule.selectorText).length,
            1,
            'only previous rule remains after failed round'
        );
        check.equal(getComputedStyle(failEl).color, RGB.green, 'element keeps previous styling after failure');

        const styleFnBoom = new Error('style function boom');
        const caughtStyleFn = expectThrow(
            check,
            () => failScope.render(() => failScope.css(() => {
                throw styleFnBoom;
            })),
            Error,
            'throwing style function aborts render'
        );
        check.equal(caughtStyleFn, styleFnBoom, 'original style-function error thrown as-is');
        check.equal(getComputedStyle(failEl).color, RGB.green, 'previous styling intact after style-fn failure');

        const thenableError = expectThrow(
            check,
            () => failScope.render(() => Promise.resolve({ delayed: true })),
            TypeError,
            'thenable return aborts with TypeError'
        );
        check.ok(thenableError instanceof TypeError, 'thenable rejection is a TypeError');
        check.ok(findScopeRule(failRoot.root, '.' + greenCls), 'previous rules intact after thenable abort');

        const orangeCls = failScope.render(() => failScope.css({ color: 'orange' }));
        failEl.className = orangeCls;
        check.equal(getComputedStyle(failEl).color, RGB.orange, 'successful retry after failures works');
        check.ok(!findScopeRule(failRoot.root, '.' + greenCls), 'old green replaced on retry');
        check.equal(scopeRules(failRoot.root).filter((rule) => rule.selectorText).length, 1, 'no accumulation after retry');

        // ------------------------------------------------------------------
        // 6. A's render synchronously commits B's render; A failing keeps B
        // ------------------------------------------------------------------
        const scopeA = track(createStyleScope(document));
        const scopeB = track(createStyleScope(document));

        const bIndigo = scopeB.render(() => scopeB.css({ color: 'indigo' }));
        const bIndigoEl = document.createElement('p');
        bIndigoEl.className = bIndigo;
        fixture.appendChild(bIndigoEl);
        check.equal(getComputedStyle(bIndigoEl).color, RGB.indigo, 'B initial commit works');

        let bTeal;
        let aCrimson;
        const aBoom = new Error('A fails after B committed');
        const caughtA = expectThrow(
            check,
            () =>
                scopeA.render(() => {
                    // Nested cross-scope render: B commits independently.
                    scopeB.render(() => {
                        bTeal = scopeB.css({ color: 'teal' });
                    });
                    aCrimson = scopeA.css({ color: 'crimson' });
                    throw aBoom;
                }),
            Error,
            'A render failure propagates'
        );
        check.equal(caughtA, aBoom, 'A original error preserved');

        check.ok(findScopeRule(document, '.' + bTeal), 'B nested commit survives A failure');
        check.ok(!findScopeRule(document, '.' + bIndigo), 'B round replacement (indigo) committed');
        check.ok(!findScopeRule(document, '.' + aCrimson), 'A failed-round rule absent');
        const bTealEl = document.createElement('p');
        bTealEl.className = bTeal;
        fixture.appendChild(bTealEl);
        check.equal(getComputedStyle(bTealEl).color, RGB.teal, 'B element styled after A failure');

        const aNavy = scopeA.render(() => scopeA.css({ color: 'navy' }));
        const aNavyEl = document.createElement('p');
        aNavyEl.className = aNavy;
        fixture.appendChild(aNavyEl);
        check.equal(getComputedStyle(aNavyEl).color, RGB.navy, 'A usable after its failed round');

        scopeA.dispose();
        scopeB.dispose();
        check.ok(!scopeStyle(document), 'document scope sheet removed after A/B dispose');

        // ------------------------------------------------------------------
        // 7. Two shadow roots manage independent rules; dispose preserves
        //    external <style> and legacy css.bind({target}) content
        // ------------------------------------------------------------------
        const shadowOne = attachShadowHost(fixture);
        const shadowTwo = attachShadowHost(fixture);
        const shScope1 = track(createStyleScope(shadowOne.root));
        const shScope2 = track(createStyleScope(shadowTwo.root));

        let orchid1, orchid2;
        shScope1.render(() => {
            orchid1 = shScope1.css({ color: 'orchid' });
        });
        shScope2.render(() => {
            orchid2 = shScope2.css({ color: 'orchid' });
        });
        check.equal(orchid1, orchid2, 'same content keeps stable id across shadow roots');

        const shEl1 = document.createElement('p');
        shEl1.className = orchid1;
        shadowOne.root.appendChild(shEl1);
        const shEl2 = document.createElement('p');
        shEl2.className = orchid2;
        shadowTwo.root.appendChild(shEl2);
        check.equal(getComputedStyle(shEl1).color, RGB.orchid, 'shadow root 1 rule applies');
        check.equal(getComputedStyle(shEl2).color, RGB.orchid, 'shadow root 2 rule applies');
        check.ok(shadowOne.root.querySelector('#_goober_scope'), 'shadow 1 owns a scope sheet');
        check.ok(shadowTwo.root.querySelector('#_goober_scope'), 'shadow 2 owns a scope sheet');
        check.ok(findScopeRule(shadowOne.root, '.' + orchid1), 'rule physically in shadow 1 sheet');
        check.ok(findScopeRule(shadowTwo.root, '.' + orchid2), 'rule physically in shadow 2 sheet');
        check.ok(!document.querySelector('#_goober_scope'), 'shadow-only rules do not create a document scope sheet');

        // External (hand-written) stylesheet inside shadow one.
        const externalStyle = document.createElement('style');
        externalStyle.textContent = '.external-lime{color:lime;}';
        shadowOne.root.appendChild(externalStyle);
        const externalEl = document.createElement('span');
        externalEl.className = 'external-lime';
        shadowOne.root.appendChild(externalEl);
        check.equal(getComputedStyle(externalEl).color, RGB.lime, 'external shadow style applies');

        // Traditional goober css bound to the same shadow root.
        const legacyShadowCls = legacyCss.bind({ target: shadowOne.root })({ color: 'orange' });
        const legacyShadowEl = document.createElement('b');
        legacyShadowEl.className = legacyShadowCls;
        shadowOne.root.appendChild(legacyShadowEl);
        check.equal(getComputedStyle(legacyShadowEl).color, RGB.orange, 'legacy bound css works in shadow');
        check.ok(shadowOne.root.querySelector('#_goober'), 'legacy shadow sheet exists');

        // Dispose scope 1: its sheet/rules go, everything else stays.
        shScope1.dispose();
        check.ok(!shadowOne.root.querySelector('#_goober_scope'), 'disposed scope sheet removed from shadow 1');
        check.ok(externalStyle.parentNode === shadowOne.root, 'external style element stays attached');
        check.ok(legacyShadowEl.parentNode === shadowOne.root, 'legacy element stays in shadow');
        check.equal(getComputedStyle(externalEl).color, RGB.lime, 'external style survives scope dispose');
        check.equal(getComputedStyle(legacyShadowEl).color, RGB.orange, 'legacy css content survives scope dispose');
        check.ok(shadowOne.root.querySelector('#_goober'), 'legacy #_goober sheet survives scope dispose');

        // Scope 2 and its element keep working independently.
        check.equal(getComputedStyle(shEl2).color, RGB.orchid, 'shadow 2 unaffected by shadow 1 dispose');
        check.ok(shadowTwo.root.querySelector('#_goober_scope'), 'shadow 2 scope sheet remains');
        shScope2.dispose();
        check.ok(!shadowTwo.root.querySelector('#_goober_scope'), 'shadow 2 scope sheet removed on dispose');

        // A hand-written document style also survives all scope activity.
        const docExternal = document.createElement('style');
        docExternal.textContent = '.doc-external-lime{color:lime;}';
        document.head.appendChild(docExternal);
        const docExternalEl = document.createElement('div');
        docExternalEl.className = 'doc-external-lime';
        fixture.appendChild(docExternalEl);
        check.equal(getComputedStyle(docExternalEl).color, RGB.lime, 'external document style applies');

        // ------------------------------------------------------------------
        // 8. Original css/styled comparison path + theme + prefixer +
        //    scope styled inheritance
        // ------------------------------------------------------------------
        const legacyCls = legacyCss({ color: 'navy' });
        const legacyEl = document.createElement('p');
        legacyEl.className = legacyCls;
        fixture.appendChild(legacyEl);
        check.equal(getComputedStyle(legacyEl).color, RGB.navy, 'original css path still works');
        check.ok(document.querySelector('#_goober').textContent.includes('.' + legacyCls), 'legacy rule in #_goober sheet');

        const LegacyThemeBox = legacyStyled('span')(({ theme }) => ({ color: theme.color }));
        const legacyThemeNode = LegacyThemeBox({ children: 'theme-hook' });
        fixture.appendChild(legacyThemeNode);
        check.equal(getComputedStyle(legacyThemeNode).color, RGB.blue, 'legacy styled theme hook works');

        const legacyOverrideNode = LegacyThemeBox({ theme: { color: 'purple' }, children: 'override' });
        fixture.appendChild(legacyOverrideNode);
        check.equal(getComputedStyle(legacyOverrideNode).color, RGB.purple, 'legacy explicit theme override works');

        // Prefixer hook through a scope compile.
        const pfRoot = attachShadowHost(fixture);
        const pfScope = track(createStyleScope(pfRoot.root));
        let pfCls;
        pfScope.render(() => {
            pfCls = pfScope.css({ backdropFilter: 'blur(3px)' });
        });
        const pfText = scopeStyle(pfRoot.root).textContent;
        check.ok(pfText.includes('-webkit-backdrop-filter:blur(3px)'), 'scope rule runs through prefixer');
        check.ok(pfText.includes('backdrop-filter:blur(3px)'), 'scope rule keeps standard declaration');
        const pfEl = document.createElement('div');
        pfEl.className = pfCls;
        pfRoot.root.appendChild(pfEl);
        check.ok(!!getComputedStyle(pfEl), 'prefixed scope element computes');

        // Scope styled: early definition, render-time generation, theme and
        // inheritance ordering (base must precede derived for equal specificity).
        const styledRoot = attachShadowHost(fixture);
        const styledScope = track(createStyleScope(styledRoot.root));

        const BaseCard = styledScope.styled('div')(({ theme }) => ({
            color: theme.color,
            border: '1px solid black'
        }));
        const DerivedCard = styledScope.styled(BaseCard)(({ theme }) => ({ color: 'red' }));
        const ThemedSpan = styledScope.styled('span')(({ theme }) => ({ color: theme.color }));

        let inheritanceNode;
        let themedDefault;
        let themedOverride;
        styledScope.render(() => {
            inheritanceNode = DerivedCard({ children: 'inherit' });
            themedDefault = ThemedSpan({ children: 'default-theme' });
            themedOverride = ThemedSpan({ theme: { color: 'purple' }, children: 'custom-theme' });
        });
        styledRoot.root.appendChild(inheritanceNode);
        styledRoot.root.appendChild(themedDefault);
        styledRoot.root.appendChild(themedOverride);

        check.equal(getComputedStyle(themedDefault).color, RGB.blue, 'scope styled receives global theme hook');
        check.equal(getComputedStyle(themedOverride).color, RGB.purple, 'scope styled honors explicit theme prop');
        check.equal(getComputedStyle(inheritanceNode).color, RGB.red, 'scope styled inheritance override wins');

        // The node className is `<Base own class> <Derived propagated class>`
        // because the base component renders after the derived one in the
        // synchronous pragma chain and prepends its own generated class.
        const nodeClasses = inheritanceNode.className.split(/\s+/).filter(Boolean);
        check.ok(nodeClasses.length >= 2, 'inheritance node carries base + derived classes: ' + inheritanceNode.className);
        const baseClass = nodeClasses[0];
        const derivedClass = nodeClasses[nodeClasses.length - 1];
        const baseIndex = styleRuleIndex(styledRoot.root, baseClass);
        const derivedIndex = styleRuleIndex(styledRoot.root, derivedClass);
        check.ok(baseIndex !== -1 && derivedIndex !== -1, 'both inheritance rules present');
        check.ok(baseIndex < derivedIndex, `base rule (${baseClass}@${baseIndex}) precedes derived (${derivedClass}@${derivedIndex})`);

        // Legacy content remains intact after every scope round/dispose.
        check.equal(getComputedStyle(legacyEl).color, RGB.navy, 'legacy css survives scope lifecycle');
        check.equal(getComputedStyle(legacyThemeNode).color, RGB.blue, 'legacy styled survives scope lifecycle');
        check.equal(getComputedStyle(docExternalEl).color, RGB.lime, 'document external style survives scope lifecycle');

        // Ensure the legacy keyframes entry still compiles through the chain.
        const legacyKf = legacyKeyframes({ from: { opacity: 0 }, to: { opacity: 1 } });
        check.ok(document.querySelector('#_goober').textContent.includes('@keyframes ' + legacyKf), 'legacy keyframes path intact');
    } finally {
        for (const scope of trackedScopes) {
            try {
                scope.dispose();
            } catch {
                /* already disposed or guarded */
            }
        }
        fixture.remove();
    }
}
