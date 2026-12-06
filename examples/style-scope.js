import { createStyleScope, setup } from '../src/index.js';

// Real-DOM pragma so scope styled() components produce live elements.
const h = (tag, props) => {
    if (typeof tag === 'function') return tag(props);
    const el = document.createElement(tag);
    for (const [key, value] of Object.entries(props || {})) {
        if (key === 'children') el.textContent = value;
        else if (key === 'className') el.className = value;
        else if (key !== 'theme') el.setAttribute(key, value);
    }
    return el;
};

const THEMES = [
    { name: 'day', bg: '#e8f1ff', fg: '#123a66', accent: '#2b6cb0' },
    { name: 'night', bg: '#15202e', fg: '#dce7f5', accent: '#7db4f0' }
];

// Identical keyframes body in both scopes: goober's stable hash gives both
// panels the same animation name and the target keeps one @keyframes rule.
const PULSE = {
    from: { transform: 'scale(1)' },
    '50%': { transform: 'scale(1.04)' },
    to: { transform: 'scale(1)' }
};

// Identical structural card style: one physical rule shared by both panels.
const cardStyle = (anim) => ({
    padding: '18px',
    borderRadius: '12px',
    border: '2px solid currentColor',
    animation: anim + ' 1.6s ease-in-out infinite',
    minHeight: '92px'
});

const themeStyle = (theme) => ({
    background: theme.bg,
    color: theme.fg
});

export function mount(container) {
    setup(h);

    // Both scopes write to the same Document, so rules are shared per target.
    const scopeA = createStyleScope(document);
    const scopeB = createStyleScope(document);

    const root = document.createElement('div');
    root.style.cssText = 'display:flex;gap:16px;flex-wrap:wrap;font-family:system-ui,sans-serif';

    const header = document.createElement('div');
    header.style.cssText = 'flex-basis:100%';
    header.innerHTML =
        '<strong>createStyleScope</strong> — two scopes, one target: ' +
        'identical rules share a single physical sheet entry';
    root.append(header);

    const inspector = document.createElement('pre');
    inspector.style.cssText =
        'flex-basis:100%;margin:0;padding:10px;background:#f4f4f5;border-radius:8px;font-size:12px';
    root.append(inspector);

    const createPanel = (title, scope) => {
        const panel = document.createElement('section');
        panel.style.cssText = 'flex:1;min-width:260px;display:flex;flex-direction:column;gap:10px';

        const titleEl = document.createElement('h3');
        titleEl.style.margin = '0';
        titleEl.textContent = title;

        const toolbar = document.createElement('div');
        toolbar.style.cssText = 'display:flex;gap:8px';
        const themeBtn = document.createElement('button');
        themeBtn.textContent = 'Toggle theme';
        const closeBtn = document.createElement('button');
        closeBtn.textContent = 'Close this group';
        toolbar.append(themeBtn, closeBtn);

        const body = document.createElement('div');
        panel.append(titleEl, toolbar, body);

        let themeIndex = 0;
        let closed = false;
        let lastClasses = null;

        const renderPanel = () => {
            if (closed) return;
            const theme = THEMES[themeIndex];
            const result = scope.render(() => {
                const anim = scope.keyframes(PULSE);
                const boxClass = scope.css(cardStyle(anim));
                const toneClass = scope.css(themeStyle(theme));

                const card = document.createElement('div');
                card.className = boxClass + ' ' + toneClass;
                card.textContent = title + ' / ' + theme.name + ' theme';

                const readout = document.createElement('p');
                readout.style.cssText = 'margin:8px 0 0;font-size:12px';
                readout.textContent =
                    'shared class ' + boxClass + ' · animation ' + anim + ' · tone class ' + toneClass;

                const fragment = document.createElement('div');
                fragment.append(card, readout);
                return { fragment, boxClass, toneClass, anim, card };
            });

            body.replaceChildren(result.fragment);
            lastClasses = result;
            updateInspector();
            return result;
        };

        themeBtn.addEventListener('click', () => {
            themeIndex = (themeIndex + 1) % THEMES.length;
            renderPanel();
        });

        closeBtn.addEventListener('click', () => {
            if (closed) return;
            closed = true;
            // Releasing this scope only withdraws rules nobody else owns;
            // the other panel's shared rules stay live.
            scope.dispose();
            panel.remove();
            updateInspector();
        });

        return { panel, renderPanel, isClosed: () => closed, getClasses: () => lastClasses, scope };
    };

    const panelA = createPanel('Preview A', scopeA);
    const panelB = createPanel('Preview B', scopeB);
    root.append(panelA.panel, panelB.panel);
    container.append(root);

    // Hoisted so the panel closures above can call it; panelA/panelB are only
    // dereferenced at call time, after both have been constructed.
    function updateInspector() {
        const sheet = document.querySelector('#_goober-scope');
        const rules = sheet ? sheet.sheet.cssRules.length : 0;
        const a = panelA.isClosed() ? null : panelA.getClasses();
        const b = panelB.isClosed() ? null : panelB.getClasses();
        const lines = [
            'physical rules in #_goober-scope: ' + rules,
            'A: ' + (a ? 'open, box=' + a.boxClass + ' anim=' + a.anim : 'closed/disposed'),
            'B: ' + (b ? 'open, box=' + b.boxClass + ' anim=' + b.anim : 'closed/disposed')
        ];
        if (a && b) {
            lines.push(
                'shared box class identical: ' + (a.boxClass === b.boxClass),
                'shared animation identical: ' + (a.anim === b.anim)
            );
        }
        if (a && !b) {
            const live = getComputedStyle(a.card).backgroundColor;
            lines.push('A keeps rendering after B closed — computed background: ' + live);
        }
        if (b && !a) {
            const live = getComputedStyle(b.card).backgroundColor;
            lines.push('B keeps rendering after A closed — computed background: ' + live);
        }
        inspector.textContent = lines.join('\n');
    }

    panelA.renderPanel();
    panelB.renderPanel();
    updateInspector();

    return function cleanup() {
        scopeA.dispose();
        scopeB.dispose();
        root.remove();
    };
}
