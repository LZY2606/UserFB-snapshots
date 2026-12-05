import { createStyleScope } from '../style-scope';
import { setup } from '../../styled';

// jsdom-based coverage for createStyleScope. The task's authoritative browser
// coverage lives in /test/style-scope.js (run by task_support/run.mjs); this
// suite guards the state machine inside the upstream Jest toolchain.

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

describe('createStyleScope', () => {
    let scopes;
    beforeEach(() => {
        scopes = [];
        setup(h, undefined, () => ({ color: 'blue' }));
    });
    afterEach(() => {
        for (const scope of scopes) {
            try {
                scope.dispose();
            } catch {
                /* already disposed */
            }
        }
    });
    const track = (scope) => {
        scopes.push(scope);
        return scope;
    };
    const scopeSheet = (root = document) => root.querySelector('#_goober_scope');
    const rules = (root = document) => {
        const sheet = scopeSheet(root);
        return sheet && sheet.sheet ? Array.from(sheet.sheet.cssRules) : [];
    };
    const ruleFor = (root, selector) => rules(root).find((r) => r.selectorText === selector);

    it('exposes the API and enforces synchronous render guards', () => {
        const scope = track(createStyleScope(document));
        expect(typeof scope.css).toBe('function');
        expect(typeof scope.keyframes).toBe('function');
        expect(typeof scope.styled).toBe('function');
        expect(typeof scope.render).toBe('function');
        expect(typeof scope.dispose).toBe('function');

        expect(scope.render(() => 42)).toBe(42);
        expect(() => scope.css({ color: 'red' })).toThrow(/synchronous render/);
        expect(() => scope.keyframes({ from: { opacity: 0 } })).toThrow(/synchronous render/);

        expect(() => scope.render(() => scope.render(() => {}))).toThrow(/nested/);
        let disposeError;
        scope.render(() => {
            try {
                scope.dispose();
            } catch (e) {
                disposeError = e;
            }
            return scope.css({ color: 'black' });
        });
        expect(disposeError).toBeInstanceOf(Error);
        expect(scope.render(() => 'alive')).toBe('alive');

        scope.dispose();
        scope.dispose();
        expect(() => scope.render(() => {})).toThrow(/disposed/);
        expect(() => scope.css({})).toThrow(/disposed/);
        expect(() => scope.keyframes({})).toThrow(/disposed/);
        expect(() => scope.styled('div')).toThrow(/disposed/);
    });

    it('replaces the round set without accumulating rules', () => {
        const scope = track(createStyleScope(document));
        const el = document.createElement('p');
        document.body.appendChild(el);

        for (const color of ['red', 'blue', 'orange']) {
            let cls;
            scope.render(() => {
                cls = scope.css({ color });
            });
            el.className = cls;
            expect(getComputedStyle(el).color).toBe(color);
            expect(rules(document).filter((r) => r.selectorText).length).toBe(1);
            expect(ruleFor(document, '.' + cls)).toBeTruthy();
        }
        el.remove();
    });

    it('shares one physical rule across scopes with reference-counted release', () => {
        const a = track(createStyleScope(document));
        const b = track(createStyleScope(document));
        let ca, cb, kfa, kfb, animA, animB;

        a.render(() => {
            ca = a.css({ color: 'teal' });
            kfa = a.keyframes({ from: { opacity: 0 }, to: { opacity: 1 } });
            animA = a.css({ animation: `${kfa} 2s linear` });
        });
        b.render(() => {
            cb = b.css({ color: 'teal' });
            kfb = b.keyframes({ from: { opacity: 0 }, to: { opacity: 1 } });
            animB = b.css({ animation: `${kfb} 1s linear` });
        });

        expect(ca).toBe(cb);
        expect(kfa).toBe(kfb);
        expect(rules(document).filter((r) => r.selectorText === '.' + ca).length).toBe(1);
        expect(rules(document).filter((r) => r.name === kfa).length).toBe(1);

        // A drops everything except the shared color rule.
        a.render(() => {
            ca = a.css({ color: 'teal' });
        });
        expect(ruleFor(document, '.' + animA)).toBeUndefined();
        expect(rules(document).find((r) => r.name === kfa)).toBeTruthy();
        expect(ruleFor(document, '.' + animB)).toBeTruthy();
        expect(ruleFor(document, '.' + ca)).toBeTruthy();

        // B drops the animation stack too.
        b.render(() => {
            cb = b.css({ color: 'teal' });
        });
        expect(rules(document).find((r) => r.name === kfa)).toBeUndefined();
        expect(ruleFor(document, '.' + animB)).toBeUndefined();
        expect(ruleFor(document, '.' + cb)).toBeTruthy();

        a.dispose();
        expect(ruleFor(document, '.' + cb)).toBeTruthy();
        b.dispose();
        expect(ruleFor(document, '.' + cb)).toBeUndefined();
        expect(scopeSheet(document)).toBeNull();
    });

    it('keeps first-entry order stable and appends re-entered rules', () => {
        const host = document.createElement('div');
        document.body.appendChild(host);
        const shadow = host.attachShadow ? host.attachShadow({ mode: 'open' }) : document;
        const scope = track(createStyleScope(shadow));
        const other = track(createStyleScope(shadow));

        let a, b;
        scope.render(() => {
            a = scope.css({ color: 'red' });
            b = scope.css({ color: 'blue' });
        });
        const indexOf = (cls) =>
            rules(shadow)
                .filter((r) => r.selectorText)
                .findIndex((r) => r.selectorText === '.' + cls);
        expect(indexOf(a)).toBeLessThan(indexOf(b));

        scope.render(() => {
            scope.css({ color: 'red' });
            scope.css({ color: 'blue' });
        });
        other.render(() => {
            other.css({ color: 'red' });
            other.css({ color: 'blue' });
        });
        expect(indexOf(a)).toBe(0);
        expect(indexOf(b)).toBe(1);

        scope.render(() => {
            b = scope.css({ color: 'blue' });
        });
        other.dispose();
        expect(ruleFor(shadow, '.' + a)).toBeUndefined();
        expect(indexOf(b)).toBe(0);

        scope.render(() => {
            a = scope.css({ color: 'red' });
            b = scope.css({ color: 'blue' });
        });
        expect(indexOf(b)).toBeLessThan(indexOf(a));
        host.remove();
    });

    it('rolls back failed rounds, rejects thenables and allows retry', () => {
        const scope = track(createStyleScope(document));
        const green = scope.render(() => scope.css({ color: 'green' }));
        const boom = new Error('boom');
        let purple;
        expect(() =>
            scope.render(() => {
                purple = scope.css({ color: 'purple' });
                scope.css`color: ${() => {
                    throw boom;
                }};`;
            })
        ).toThrow(boom);
        expect(ruleFor(document, '.' + green)).toBeTruthy();
        expect(ruleFor(document, '.' + purple)).toBeUndefined();

        expect(() => scope.render(() => Promise.resolve(1))).toThrow(TypeError);
        expect(ruleFor(document, '.' + green)).toBeTruthy();

        const orange = scope.render(() => scope.css({ color: 'orange' }));
        expect(ruleFor(document, '.' + green)).toBeUndefined();
        expect(ruleFor(document, '.' + orange)).toBeTruthy();
    });

    it('keeps B commit when A fails after synchronously calling B.render', () => {
        const a = track(createStyleScope(document));
        const b = track(createStyleScope(document));
        let bTeal, aCrimson;
        expect(() =>
            a.render(() => {
                b.render(() => {
                    bTeal = b.css({ color: 'teal' });
                });
                aCrimson = a.css({ color: 'crimson' });
                throw new Error('A fails');
            })
        ).toThrow('A fails');
        expect(ruleFor(document, '.' + bTeal)).toBeTruthy();
        expect(ruleFor(document, '.' + aCrimson)).toBeUndefined();
        expect(a.render(() => a.css({ color: 'navy' }))).toEqual(expect.any(String));
    });

    it('routes scope styled through the theme hook and inheritance order', () => {
        const scope = track(createStyleScope(document));

        const Base = scope.styled('div')(({ theme }) => ({ color: theme.color, border: '1px solid black' }));
        const Derived = scope.styled(Base)(() => ({ color: 'red' }));
        const Themed = scope.styled('span')(({ theme }) => ({ color: theme.color }));

        let node, themed, override;
        scope.render(() => {
            node = Derived({ children: 'x' });
            themed = Themed({ children: 'y' });
            override = Themed({ theme: { color: 'purple' }, children: 'z' });
        });
        document.body.appendChild(node);
        document.body.appendChild(themed);
        document.body.appendChild(override);

        expect(getComputedStyle(themed).color).toBe('blue');
        expect(getComputedStyle(override).color).toBe('purple');
        expect(getComputedStyle(node).color).toBe('red');

        const classes = node.className.split(/\s+/).filter(Boolean);
        const allRules = rules(document);
        const baseIndex = allRules.findIndex((r) => r.selectorText === '.' + classes[0]);
        const derivedIndex = allRules.findIndex((r) => r.selectorText === '.' + classes[classes.length - 1]);
        expect(baseIndex).toBeLessThan(derivedIndex);
    });
});
