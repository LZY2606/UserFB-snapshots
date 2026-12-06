import * as goober from '../src/index.js';

const { css, glob, keyframes, styled, setup, createStyleScope } = goober;

// Minimal DOM pragma, mirroring the one used by the baseline suite.
const h = (tag, props) => {
    if (typeof tag === 'function') return tag(props);
    const el = document.createElement(tag);
    for (const [key, value] of Object.entries(props || {})) {
        if (key === 'children') el.textContent = value;
        else if (key === 'className') el.className = value;
        else if (key !== 'theme' && key !== 'color') el.setAttribute(key, value);
    }
    return el;
};

const scopeSheet = (target) => target.querySelector('#_goober-scope');
const scopeText = (target) => (scopeSheet(target) ? scopeSheet(target).textContent : '');
const scopeRuleCount = (target) => {
    const sheet = scopeSheet(target);
    return sheet ? sheet.sheet.cssRules.length : 0;
};

const expectThrow = (check, fn, label, Ctor) => {
    let threw = false;
    try {
        fn();
    } catch (e) {
        threw = true;
        if (Ctor) check.ok(e instanceof Ctor, label + ': expected ' + Ctor.name);
    }
    check.ok(threw, label);
};

export async function run(check) {
    setup(h);
    const container = document.createElement('div');
    document.body.append(container);

    // ------------------------------------------------------------------
    // Control path: the original css/keyframes/styled APIs keep working
    // and keep owning their own #_goober sheet.
    // ------------------------------------------------------------------
    const legacyClass = css({ color: 'red', '&:focus': { color: 'green' } });
    const legacyNode = document.createElement('p');
    legacyNode.className = legacyClass;
    container.append(legacyNode);
    check.equal(getComputedStyle(legacyNode).color, 'rgb(255, 0, 0)', 'legacy css computed style');
    const legacySheet = document.querySelector('#_goober');
    const legacyTextBefore = legacySheet.textContent;
    check.equal(css({ color: 'red', '&:focus': { color: 'green' } }), legacyClass, 'legacy stable class');
    check.equal(legacySheet.textContent, legacyTextBefore, 'legacy sheet not duplicated');

    const LegacyBox = styled('span')((props) => ({ color: props.tone }));
    const legacyStyled = LegacyBox({ tone: 'purple' });
    container.append(legacyStyled);
    check.equal(getComputedStyle(legacyStyled).color, 'rgb(128, 0, 128)', 'legacy styled computed style');
    // Full legacy baseline after every legacy rule above has been written.
    const legacyBaseline = legacySheet.textContent;

    const legacyHost = document.createElement('div');
    container.append(legacyHost);
    const legacyShadow = legacyHost.attachShadow({ mode: 'open' });
    const shadowClass = css.bind({ target: legacyShadow })({ color: 'orange' });
    const shadowNode = document.createElement('b');
    shadowNode.className = shadowClass;
    legacyShadow.append(shadowNode);
    check.equal(getComputedStyle(shadowNode).color, 'rgb(255, 165, 0)', 'legacy shadow target computed');
    check.equal(legacyShadow.querySelectorAll('#_goober').length, 1, 'legacy local sheet created');

    // ------------------------------------------------------------------
    // 1. render() returns the callback value, same-round duplicates are
    // held once and rules land in a separate scope-owned sheet.
    // ------------------------------------------------------------------
    const scope = createStyleScope(document);
    let generated;
    const ret = scope.render(() => {
        generated = scope.css({ color: 'teal' });
        check.equal(scope.css({ color: 'teal' }), generated, 'same content -> same class in round');
        return { value: 42 };
    });
    check.deepEqual(ret, { value: 42 }, 'render forwards the return value');
    check.equal(scopeRuleCount(document), 1, 'duplicate generation held once');
    check.ok(scopeText(document).includes('.' + generated + '{color:teal;}'), 'scope rule physically present');
    check.ok(legacySheet.textContent === legacyBaseline, 'scope writes never touch #_goober');

    // Styled components may be defined ahead of any render.
    const DynamicBox = scope.styled('div')((props) => ({
        color: props.color,
        padding: props.pad + 'px'
    }));
    expectThrow(check, () => DynamicBox({ color: 'red', pad: 4 }), 'styled rule generation outside render throws');
    expectThrow(check, () => scope.css({ color: 'maroon' }), 'scope css outside render throws');
    expectThrow(check, () => scope.keyframes({ from: { opacity: 0 } }), 'scope keyframes outside render throws');
    expectThrow(check, () => createStyleScope(null), 'null target rejected', TypeError);
    expectThrow(check, () => createStyleScope({}), 'non-DOM target rejected', TypeError);

    // Tagged templates flow through the same compile chain. goober hashes
    // template text and object payloads independently (upstream behavior);
    // each form still gets a stable identifier and a real rule.
    let templateClass, templateAnim, templateClassAgain;
    scope.render(() => {
        templateClass = scope.css`color: teal;`;
        templateClassAgain = scope.css`color: teal;`;
        templateAnim = scope.keyframes`from { opacity: 0; } to { opacity: 1; }`;
    });
    check.equal(templateClass, templateClassAgain, 'tagged template keeps a stable hash');
    check.ok(/^go\d+$/.test(templateClass), 'template produces a goober class name');
    check.ok(scopeText(document).includes('.' + templateClass + '{color:teal;}'), 'tagged template rule present');
    check.ok(scopeText(document).includes('@keyframes ' + templateAnim + '{'), 'tagged keyframes rule present');
    check.equal(scopeRuleCount(document), 2, 'template round holds its css and keyframes rules');
    check.ok(!scopeText(document).includes('.' + generated + '{'), 'previous-round object rule was replaced');
    // Release the probe rules so section 2 starts from an empty sheet.
    scope.render(() => {});
    check.equal(scopeRuleCount(document), 0, 'empty render releases the whole previous set');

    // ------------------------------------------------------------------
    // 2. Dynamic props across rounds: replaced rules do not accumulate.
    // ------------------------------------------------------------------
    let dynamicNode;
    const colors = ['red', 'green', 'blue', 'orange'];
    let previousClass = null;
    for (const color of colors) {
        scope.render(() => {
            dynamicNode = DynamicBox({ color, pad: 4 });
        });
        const currentClass = dynamicNode.className;
        check.equal(scopeRuleCount(document), 1, 'round ' + color + ' keeps a single physical rule');
        check.ok(scopeText(document).includes('color:' + color), 'round ' + color + ' rule present');
        if (previousClass) {
            check.ok(
                !scopeText(document).includes('color:' + colors[colors.indexOf(color) - 1]),
                'round ' + color + ' drops the previous rule'
            );
        }
        container.append(dynamicNode);
        check.equal(getComputedStyle(dynamicNode).color, color === 'red' ? 'rgb(255, 0, 0)' : color === 'green' ? 'rgb(0, 128, 0)' : color === 'blue' ? 'rgb(0, 0, 255)' : 'rgb(255, 165, 0)', 'dynamic computed color ' + color);
        previousClass = currentClass;
    }
    scope.dispose();
    check.equal(scopeRuleCount(document), 0, 'section scope withdrawal leaves a clean sheet');

    // ------------------------------------------------------------------
    // 3. Shared rules and animations: stable identifiers, one physical
    // rule per target, last owner release.
    // ------------------------------------------------------------------
    const scopeA = createStyleScope(document);
    const scopeB = createStyleScope(document);
    let sharedA, sharedB, animA, animB, animCssA, animCssB;
    const keyframeBody = { from: { opacity: '0' }, to: { opacity: '1' } };
    scopeA.render(() => {
        sharedA = scopeA.css({ color: 'green' });
        animA = scopeA.keyframes(keyframeBody);
        animCssA = scopeA.css({ animation: animA + ' 1s' });
    });
    scopeB.render(() => {
        sharedB = scopeB.css({ color: 'green' });
        animB = scopeB.keyframes(keyframeBody);
        animCssB = scopeB.css({ animation: animB + ' 1s' });
    });
    check.equal(sharedA, sharedB, 'shared content keeps the same goober class across scopes');
    check.equal(animA, animB, 'shared keyframes keep the same animation name');
    check.equal(animCssA, animCssB, 'shared animation consumer keeps the same class');
    check.equal(scopeRuleCount(document), 3, 'shared content produces one physical rule each');
    check.ok(scopeText(document).includes('@keyframes ' + animA + '{'), 'real keyframes rule in sheet');

    const sharedNode = document.createElement('i');
    sharedNode.className = sharedA;
    container.append(sharedNode);
    check.equal(getComputedStyle(sharedNode).color, 'rgb(0, 128, 0)', 'shared rule applies');
    const animatedNode = document.createElement('i');
    animatedNode.className = animCssA;
    container.append(animatedNode);
    check.equal(getComputedStyle(animatedNode).animationName, animA, 'shared animation applies');

    // A leaves everything: B is still an owner, nothing may be withdrawn.
    scopeA.render(() => {});
    check.equal(scopeRuleCount(document), 3, 'remaining owner keeps every shared rule');
    check.equal(getComputedStyle(sharedNode).color, 'rgb(0, 128, 0)', 'shared rule survives first owner leaving');
    check.equal(getComputedStyle(animatedNode).animationName, animA, 'shared animation survives first owner leaving');

    // Last owner leaves: the physical rules are withdrawn.
    scopeB.dispose();
    check.equal(scopeRuleCount(document), 0, 'last owner release withdraws the rules');
    check.equal(getComputedStyle(sharedNode).color, 'rgb(0, 0, 0)', 'withdrawn rule no longer applies');
    check.equal(getComputedStyle(animatedNode).animationName, 'none', 'withdrawn animation no longer applies');

    // ------------------------------------------------------------------
    // 4. Same-specificity ordering follows first entry into the target;
    // re-renders and extra owners never move a live rule, full exit and
    // rejoin makes it a brand new rule.
    // ------------------------------------------------------------------
    const orderScope = createStyleScope(document);
    let redClass, blueClass;
    orderScope.render(() => {
        redClass = orderScope.css({ color: 'red' });
        blueClass = orderScope.css({ color: 'blue' });
    });
    const positionOf = (name) => scopeText(document).indexOf('.' + name + '{');
    check.ok(positionOf(redClass) < positionOf(blueClass), 'first-seen order red before blue');
    const competing = document.createElement('span');
    competing.className = redClass + ' ' + blueClass;
    container.append(competing);
    check.equal(getComputedStyle(competing).color, 'rgb(0, 0, 255)', 'later same-specificity rule wins');

    orderScope.render(() => {
        orderScope.css({ color: 'blue' });
        orderScope.css({ color: 'red' });
    });
    check.ok(positionOf(redClass) < positionOf(blueClass), 're-render does not reorder live rules');
    check.equal(scopeRuleCount(document), 2, 're-render still holds two rules');
    check.equal(getComputedStyle(competing).color, 'rgb(0, 0, 255)', 'cascade result stable after re-render');

    // An additional owner generating in reverse order must not move rules.
    const orderScope2 = createStyleScope(document);
    orderScope2.render(() => {
        orderScope2.css({ color: 'blue' });
        orderScope2.css({ color: 'red' });
    });
    check.ok(positionOf(redClass) < positionOf(blueClass), 'extra owner does not reorder live rules');
    check.equal(scopeRuleCount(document), 2, 'extra owner adds no physical rule');
    orderScope2.dispose();

    // Full exit and rejoin: the rules become new and take new positions.
    orderScope.render(() => {});
    check.equal(scopeRuleCount(document), 0, 'all owners gone');
    orderScope.render(() => {
        orderScope.css({ color: 'blue' });
        orderScope.css({ color: 'red' });
    });
    check.ok(positionOf(blueClass) < positionOf(redClass), 'rejoined rules take fresh positions');
    check.equal(getComputedStyle(competing).color, 'rgb(255, 0, 0)', 'new cascade winner after rejoin');
    orderScope.dispose();

    // ------------------------------------------------------------------
    // 5. A throwing interpolation aborts the round: previous rules and
    // ownership stay visible, failure-only rules never reach the page,
    // then a successful retry commits normally.
    // ------------------------------------------------------------------
    const failScope = createStyleScope(document);
    let attempt = 0;
    const flaky = () => {
        if (attempt === 0) throw new Error('boom');
        return { color: 'teal' };
    };
    failScope.render(() => failScope.css({ color: 'maroon' }));
    const sheetBeforeFailure = scopeText(document);
    check.equal(scopeRuleCount(document), 1, 'one rule before failure');

    let failureMessage = '';
    try {
        failScope.render(() => {
            failScope.css({ color: 'maroon' });
            // A rule genuinely generated this round must still stay out of
            // the physical page because the round never commits.
            failScope.css({ color: 'crimson' });
            failScope.css(flaky);
        });
    } catch (e) {
        failureMessage = e.message;
    }
    check.equal(failureMessage, 'boom', 'original error is rethrown as-is');
    check.equal(scopeText(document), sheetBeforeFailure, 'failed round changes nothing visible');
    check.ok(!scopeText(document).includes('crimson'), 'failure-only rule never entered the page');
    check.ok(!scopeText(document).includes('teal'), 'throwing interpolation produced no visible rule');
    check.equal(scopeRuleCount(document), 1, 'failed round adds no physical rule');

    // A fresh render right after the failure must not inherit its staging.
    failScope.render(() => failScope.css({ color: 'maroon' }));
    check.ok(!scopeText(document).includes('crimson'), 'staging of the failed round is fully discarded');
    check.equal(scopeRuleCount(document), 1, 'retry baseline still holds one rule');

    attempt = 1;
    const retryResult = failScope.render(() => {
        failScope.css(flaky);
        return 'retry-ok';
    });
    check.equal(retryResult, 'retry-ok', 'retry round returns the callback value');
    check.ok(scopeText(document).includes('color:teal'), 'retry commits the new rule');
    check.ok(!scopeText(document).includes('maroon'), 'retry replaces ownership with the new set');
    check.equal(scopeRuleCount(document), 1, 'retry leaves exactly one rule');
    failScope.dispose();

    // Thenable return values reject the round with a TypeError and no
    // asynchronous write is ever followed.
    const thenScope = createStyleScope(document);
    thenScope.render(() => thenScope.css({ color: 'navy' }));
    const thenSheetBefore = scopeText(document);
    let microAttempted = false;
    let microWrote = false;
    // A stray microtask scheduled during the round must not be able to
    // commit rules once the synchronous round has ended.
    const scheduleStrayWrite = () =>
        Promise.resolve().then(() => {
            microAttempted = true;
            try {
                thenScope.css({ color: 'aqua' });
                microWrote = true;
            } catch (_) {
                // no active render frame: the microtask cannot commit
            }
        });
    const fakeThenable = { then() {} };
    expectThrow(
        check,
        () =>
            thenScope.render(() => {
                scheduleStrayWrite();
                return fakeThenable;
            }),
        'thenable aborts the round',
        TypeError
    );
    expectThrow(
        check,
        () =>
            thenScope.render(() => {
                scheduleStrayWrite();
                return Promise.resolve('x');
            }),
        'promise aborts with TypeError',
        TypeError
    );
    check.equal(scopeText(document), thenSheetBefore, 'thenable round keeps previous rules');
    await Promise.resolve();
    await Promise.resolve();
    check.ok(microAttempted, 'scheduled microtask did run');
    check.ok(!microWrote, 'microtask could not write after the round ended');
    check.ok(!scopeText(document).includes('aqua'), 'no asynchronous rule entered the sheet');
    thenScope.dispose();

    // ------------------------------------------------------------------
    // 6. Nested render() across scopes: B commits independently and its
    // commit survives A failing; staging contexts never leak.
    // ------------------------------------------------------------------
    const nestedA = createStyleScope(document);
    const nestedB = createStyleScope(document);
    nestedB.render(() => nestedB.css({ color: 'olive' }));
    let nestedError = '';
    try {
        nestedA.render(() => {
            nestedA.css({ color: 'navy' });
            nestedB.render(() => {
                nestedB.css({ color: 'olive' });
                nestedB.css({ color: 'silver' });
            });
            throw new Error('A boom');
        });
    } catch (e) {
        nestedError = e.message;
    }
    check.equal(nestedError, 'A boom', 'outer error propagates');
    check.ok(!scopeText(document).includes('color:navy'), 'failed outer scope commits nothing');
    check.ok(scopeText(document).includes('color:olive') && scopeText(document).includes('color:silver'), 'inner scope commit retained');
    check.equal(scopeRuleCount(document), 2, 'only the inner scope rules are live');

    // A staging frame cannot collect rules generated for another scope.
    let crossError = false;
    nestedA.render(() => {
        try {
            nestedB.css({ color: 'fuchsia' });
        } catch (_) {
            crossError = true;
        }
        nestedA.css({ color: 'aqua' });
    });
    check.ok(crossError, 'another scope cannot borrow the active render frame');
    check.ok(!scopeText(document).includes('fuchsia'), 'cross-scope rule was not staged');
    check.ok(scopeText(document).includes('color:aqua'), 'own scope rule still committed');

    // A failing inner render does not damage the outer round.
    nestedA.render(() => {
        try {
            nestedB.render(() => {
                throw new Error('B boom');
            });
        } catch (e) {
            check.equal(e.message, 'B boom', 'inner error visible to outer scope');
        }
        nestedA.css({ color: 'lime' });
    });
    check.ok(scopeText(document).includes('color:lime'), 'outer commit proceeds after inner failure');
    nestedA.dispose();
    nestedB.dispose();

    // Recursive render on the same scope and dispose() inside its own
    // render must fail before any state changes.
    const recScope = createStyleScope(document);
    recScope.render(() => recScope.css({ color: 'coral' }));
    const recText = scopeText(document);
    expectThrow(check, () => recScope.render(() => recScope.render(() => {})), 'recursive render throws');
    expectThrow(check, () => recScope.render(() => recScope.dispose()), 'dispose inside render throws');
    check.equal(scopeText(document), recText, 'guarded failures keep the previous round');
    recScope.render(() => recScope.css({ color: 'coral' }));
    check.equal(scopeText(document), recText, 'scope remains usable after guarded failures');
    recScope.dispose();

    // ------------------------------------------------------------------
    // 7. dispose() is idempotent and every method fails afterwards;
    // scope disposal never removes legacy content.
    // ------------------------------------------------------------------
    const dieScope = createStyleScope(document);
    dieScope.render(() => dieScope.css({ color: 'chocolate' }));
    dieScope.dispose();
    dieScope.dispose(); // repeat call is a no-op
    check.equal(scopeRuleCount(document), 0, 'dispose withdraws scope rules');
    expectThrow(check, () => dieScope.css({ color: 'black' }), 'css after dispose throws');
    expectThrow(check, () => dieScope.keyframes({ from: { opacity: 0 } }), 'keyframes after dispose throws');
    expectThrow(check, () => dieScope.styled('div'), 'styled after dispose throws');
    expectThrow(check, () => dieScope.render(() => {}), 'render after dispose throws');

    check.equal(legacySheet.textContent, legacyBaseline, 'legacy #_goober content preserved through scopes');
    check.equal(getComputedStyle(legacyNode).color, 'rgb(255, 0, 0)', 'legacy rule still applies');
    glob({ body: { lineHeight: 2 } });
    const legacyTextAfterGlob = legacySheet.textContent;
    check.ok(legacyTextAfterGlob.includes('line-height:2'), 'legacy glob still writes #_goober');
    scope.dispose();
    check.equal(legacySheet.textContent, legacyTextAfterGlob, 'scope dispose never removes legacy glob rules');

    // ------------------------------------------------------------------
    // 8. Two shadow roots manage rules independently; class identifiers
    // stay stable while each target owns its own physical sheet.
    // ------------------------------------------------------------------
    const host1 = document.createElement('div');
    const host2 = document.createElement('div');
    container.append(host1, host2);
    const shadow1 = host1.attachShadow({ mode: 'open' });
    const shadow2 = host2.attachShadow({ mode: 'open' });
    const s1 = createStyleScope(shadow1);
    const s2 = createStyleScope(shadow2);
    let class1, class2, kf1, kf2;
    s1.render(() => {
        class1 = s1.css({ color: 'green' });
        kf1 = s1.keyframes({ from: { opacity: '0' }, to: { opacity: '1' } });
    });
    s2.render(() => {
        class2 = s2.css({ color: 'green' });
        kf2 = s2.keyframes({ from: { opacity: '0' }, to: { opacity: '1' } });
    });
    check.equal(class1, class2, 'same content hashes to the same class in both shadow roots');
    check.equal(kf1, kf2, 'same keyframes name in both shadow roots');
    check.equal(shadow1.querySelectorAll('#_goober-scope').length, 1, 'shadow 1 owns a sheet');
    check.equal(shadow2.querySelectorAll('#_goober-scope').length, 1, 'shadow 2 owns a sheet');
    check.equal(shadow1.querySelector('#_goober-scope').sheet.cssRules.length, 2, 'shadow 1 physical rules');
    check.equal(shadow2.querySelector('#_goober-scope').sheet.cssRules.length, 2, 'shadow 2 physical rules');
    check.ok(shadow1.querySelector('#_goober-scope').textContent.includes('.' + class1), 'shadow 1 rule text');
    check.ok(shadow2.querySelector('#_goober-scope').textContent.includes('.' + class2), 'shadow 2 rule text');

    const n1 = document.createElement('span');
    n1.className = class1;
    shadow1.append(n1);
    const n2 = document.createElement('span');
    n2.className = class2;
    shadow2.append(n2);
    check.equal(getComputedStyle(n1).color, 'rgb(0, 128, 0)', 'shadow 1 computed style');
    check.equal(getComputedStyle(n2).color, 'rgb(0, 128, 0)', 'shadow 2 computed style');

    s1.dispose();
    check.equal(scopeRuleCount(shadow1), 0, 'shadow 1 rules withdrawn');
    check.ok(!shadow1.querySelector('#_goober-scope'), 'shadow 1 sheet removed with its last rule');
    check.equal(scopeRuleCount(shadow2), 2, 'shadow 2 unaffected');
    check.equal(getComputedStyle(n2).color, 'rgb(0, 128, 0)', 'shadow 2 keeps applying its rule');
    check.equal(getComputedStyle(n1).color, 'rgb(0, 0, 0)', 'shadow 1 rule removed');
    check.ok(!document.querySelector('#_goober-scope'), 'shadow scopes never create a document sheet');
    s2.dispose();
    check.ok(!shadow2.querySelector('#_goober-scope'), 'shadow 2 sheet removed on final dispose');

    // ------------------------------------------------------------------
    // 9. Theme hook, prefixer and styled inheritance through the scope.
    // ------------------------------------------------------------------
    const prefixer = (key, val) => '-webkit-' + key + ':' + val + ';' + key + ':' + val + ';';
    setup(h, prefixer, () => ({ color: 'blue' }));
    const themedScope = createStyleScope(document);
    // `display: flex` keeps this rule's content unique so goober's global
    // parse cache cannot hand back text produced before the prefixer setup.
    const ThemedBox = themedScope.styled('span')(({ theme }) => ({
        color: theme.color,
        display: 'flex'
    }));
    let themedNode;
    themedScope.render(() => {
        themedNode = ThemedBox({ children: 'themed' });
    });
    container.append(themedNode);
    check.equal(getComputedStyle(themedNode).color, 'rgb(0, 0, 255)', 'theme hook works inside a scope');
    check.ok(scopeText(document).includes('-webkit-display:flex;'), 'prefixer runs inside the scope chain');

    let overrideNode;
    themedScope.render(() => {
        overrideNode = ThemedBox({ theme: { color: 'purple' }, children: 'override' });
    });
    container.append(overrideNode);
    check.equal(getComputedStyle(overrideNode).color, 'rgb(128, 0, 128)', 'explicit theme override works in a scope');

    const BaseCard = themedScope.styled('div')({ color: 'red' });
    const ExtendedCard = themedScope.styled(BaseCard)({ margin: '9px' });
    let extendedNode;
    themedScope.render(() => {
        extendedNode = ExtendedCard({ children: 'extended' });
    });
    container.append(extendedNode);
    check.equal(extendedNode.className.split(' ').length, 2, 'styled inheritance concatenates class names');
    check.equal(getComputedStyle(extendedNode).color, 'rgb(255, 0, 0)', 'inherited base style applies');
    check.equal(getComputedStyle(extendedNode).marginLeft, '9px', 'extending style applies');

    // Conflicting same-specificity declarations: goober's append flag puts
    // the base class rule ahead, so the extending component's value wins.
    const OverridingCard = themedScope.styled(BaseCard)({ color: 'green' });
    let overridingNode;
    themedScope.render(() => {
        overridingNode = OverridingCard({ children: 'overriding' });
    });
    container.append(overridingNode);
    check.equal(getComputedStyle(overridingNode).color, 'rgb(0, 128, 0)', 'extending rule overrides the base rule');
    const basePos = scopeText(document).indexOf('color:red;');
    const extPos = scopeText(document).indexOf('color:green;');
    check.ok(basePos > -1 && extPos > -1 && basePos < extPos, 'base rule stays ahead of the extending rule');
    themedScope.dispose();
    setup(h);

    // A scope on a shadow root never disturbs the document legacy sheet.
    check.equal(legacySheet.textContent, legacyTextAfterGlob, 'legacy sheet intact at the end');

    container.remove();
    console.log('STYLE_SPE_OK');
}
