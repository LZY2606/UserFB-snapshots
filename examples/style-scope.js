import { createStyleScope, setup } from '../src/index.js';

/**
 * Example for createStyleScope.
 *
 * Mounts two independent preview groups into `container`. Both groups use
 * two scopes bound to the same document target and render the *same* shared
 * rule/keyframes content, so goober's stable identifiers make them share one
 * physical rule each (reference counted per scope). Each group can switch its
 * own theme (re-rendering only that scope's round) and be closed
 * (dispose that scope). Closing one group releases its ownership; the shared
 * rules stay alive because the other group still owns them.
 *
 * Returns a cleanup function that removes the UI and disposes both scopes.
 */

const SHARED_BOX = {
    display: 'inline-flex',
    alignItems: 'center',
    gap: '8px',
    padding: '6px 14px',
    borderRadius: '999px',
    color: '#ffffff',
    background: 'linear-gradient(90deg, #7c3aed, #2563eb)',
    fontWeight: '700',
    fontSize: '13px',
    letterSpacing: '0.02em'
};

const SHARED_SPIN = {
    from: { transform: 'rotate(0deg)' },
    to: { transform: 'rotate(360deg)' }
};

const THEMES = [
    { name: '紫罗兰', bg: '#f5f3ff', ink: '#5b21b6', accent: '#7c3aed' },
    { name: '海洋蓝', bg: '#eff6ff', ink: '#1e40af', accent: '#2563eb' },
    { name: '暖阳橙', bg: '#fff7ed', ink: '#9a3412', accent: '#ea580c' }
];

// Minimal pragma for the scope.styled components used below.
const demoH = (tag, props) => {
    const el = document.createElement(tag);
    for (const [key, value] of Object.entries(props || {})) {
        if (key === 'children') el.textContent = value == null ? '' : String(value);
        else if (key === 'className') el.className = value;
        else if (key === 'theme' || key === 'ref') continue;
        else if (typeof value === 'string' || typeof value === 'number') el.setAttribute(key, String(value));
    }
    return el;
};

function mk(tag, style, text) {
    const el = document.createElement(tag);
    if (style) Object.assign(el.style, style);
    if (text != null) el.textContent = text;
    return el;
}

function button(label, onClick, extraStyle) {
    const btn = mk('button', {
        margin: '0 6px 0 0',
        padding: '6px 12px',
        border: '1px solid #cbd5e1',
        borderRadius: '8px',
        background: '#ffffff',
        color: '#0f172a',
        fontSize: '13px',
        cursor: 'pointer',
        ...extraStyle
    }, label);
    btn.type = 'button';
    btn.addEventListener('click', onClick);
    return btn;
}

export function mount(container) {
    // The example owns the global pragma; theme is supplied per component via
    // the explicit `theme` prop so the two groups can switch independently.
    setup(demoH);

    const scopeA = createStyleScope(document);
    const scopeB = createStyleScope(document);

    const root = mk('div', {
        fontFamily:
            '-apple-system, BlinkMacSystemFont, "Segoe UI", "PingFang SC", "Microsoft YaHei", sans-serif',
        color: '#0f172a',
        padding: '20px',
        boxSizing: 'border-box'
    });
    root.id = 'style-scope-demo';

    const title = mk('h2', { margin: '0 0 6px', fontSize: '20px' }, 'createStyleScope 双预览区');
    const subtitle = mk(
        'p',
        { margin: '0 0 16px', color: '#475569', fontSize: '13px', lineHeight: '1.6' },
        '两个独立 scope 绑定同一 document：相同内容共用 goober 稳定类名与同一条物理规则（引用计数）。切换主题只重渲染本组；关闭一组会释放它的所有权，另一组仍在使用的规则不会被删除。'
    );
    root.append(title, subtitle);

    const panels = mk('div', {
        display: 'flex',
        gap: '16px',
        flexWrap: 'wrap',
        alignItems: 'stretch'
    });
    root.appendChild(panels);

    const status = mk('div', {
        marginTop: '16px',
        padding: '10px 14px',
        borderRadius: '10px',
        background: '#f8fafc',
        border: '1px dashed #cbd5e1',
        fontSize: '12px',
        color: '#334155',
        lineHeight: '1.7'
    });
    root.appendChild(status);

    const sharedInfo = { cls: null, kf: null };

    function ruleCount() {
        const sheet = document.querySelector('#_goober_scope');
        try {
            return sheet && sheet.sheet ? sheet.sheet.cssRules.length : 0;
        } catch {
            return 0;
        }
    }

    function sharedCopies() {
        const sheet = document.querySelector('#_goober_scope');
        if (!sheet || !sheet.sheet || !sharedInfo.cls) return 0;
        try {
            return Array.from(sheet.sheet.cssRules).filter(
                (rule) => rule.selectorText === '.' + sharedInfo.cls
            ).length;
        } catch {
            return 0;
        }
    }

    function refreshStatus(message) {
        status.textContent = [
            message,
            `共享类名 ${sharedInfo.cls || '(待生成)'}${sharedInfo.kf ? `，动画名 ${sharedInfo.kf}` : ''}`,
            `scope 样式表当前物理规则 ${ruleCount()} 条`,
            `共享选择器份数 ${sharedCopies()}`
        ]
            .filter(Boolean)
            .join(' ｜ ');
    }

    function createPanel({ scope, name, accent, onClose }) {
        const panel = mk('section', {
            flex: '1 1 320px',
            minWidth: '280px',
            border: `2px solid ${accent}`,
            borderRadius: '16px',
            padding: '16px',
            background: '#ffffff',
            boxShadow: '0 1px 3px rgba(15,23,42,0.08)'
        });

        const header = mk('div', { display: 'flex', alignItems: 'center', justifyContent: 'space-between', marginBottom: '12px' });
        const heading = mk('h3', { margin: '0', fontSize: '16px', color: accent }, `预览区 ${name}`);
        const actions = mk('div', { display: 'flex' });
        const themeBtn = button(`切换 ${name} 主题`, () => state.cycleTheme());
        const closeBtn = button(`关闭 ${name} 组`, () => onClose(), {
            background: '#fee2e2',
            borderColor: '#fca5a5',
            color: '#991b1b'
        });
        actions.append(themeBtn, closeBtn);
        header.append(heading, actions);
        panel.appendChild(header);

        // Shared badge: the class is generated by THIS scope's round from the
        // same SHARED_BOX content as the other panel -> identical stable id.
        const badge = mk('span', SHARED_BOX, '共享规则');
        const dot = mk('span', {
            width: '10px',
            height: '10px',
            borderRadius: '50%',
            background: '#ffffff',
            display: 'inline-block'
        });
        badge.insertBefore(dot, badge.firstChild);
        panel.appendChild(badge);

        const themeLabel = mk('div', { marginTop: '14px', fontSize: '12px', color: '#64748b' });
        panel.appendChild(themeLabel);

        const cardSlot = mk('div', { marginTop: '8px' });
        panel.appendChild(cardSlot);

        const Card = scope.styled('div')(({ theme }) => ({
            background: theme.bg,
            color: theme.ink,
            border: `2px solid ${theme.accent}`,
            borderRadius: '12px',
            padding: '14px 16px',
            fontSize: '14px',
            lineHeight: 1.7
        }));

        const state = {
            index: 0,
            alive: true,
            card: null,
            spinCls: null,
            cycleTheme() {
                if (!state.alive) return;
                state.index = (state.index + 1) % THEMES.length;
                render();
                refreshStatus(`${name} 组切换到主题「${THEMES[state.index].name}」`);
            }
        };

        function render() {
            const theme = THEMES[state.index];
            let cardNode;
            let badgeCls;
            let kfName;
            let spinCls;
            scope.render(() => {
                // Every rule this group still uses must be regenerated in the
                // round because render replaces the scope's whole set.
                badgeCls = scope.css(SHARED_BOX);
                kfName = scope.keyframes(SHARED_SPIN);
                spinCls = scope.css({ animation: `${kfName} 0.9s linear infinite` });
                cardNode = Card({
                    theme,
                    children: `本组主题：${theme.name}（${theme.accent}）。此卡片由 scope ${name} 的 styled 组件在 render 内生成规则。`
                });
            });

            sharedInfo.cls = badgeCls;
            sharedInfo.kf = kfName;
            state.spinCls = spinCls;
            badge.className = badgeCls;
            dot.className = spinCls;
            themeLabel.textContent = `当前主题：${theme.name}`;
            cardSlot.replaceChildren(cardNode);
        }

        render();
        refreshStatus(`${name} 组已挂载并完成首轮渲染`);

        return { panel, closeBtn, state, render, scope };
    }

    const panelA = createPanel({
        scope: scopeA,
        name: 'A',
        accent: '#7c3aed',
        onClose: () => {
            if (!panelA.state.alive) return;
            panelA.state.alive = false;
            scopeA.dispose();
            panelA.panel.remove();
            refreshStatus('A 组已关闭：scope A dispose，A 独有规则与共享规则的 A 所有权释放；B 仍在使用共享规则');
        }
    });

    const panelB = createPanel({
        scope: scopeB,
        name: 'B',
        accent: '#0369a1',
        onClose: () => {
            if (!panelB.state.alive) return;
            panelB.state.alive = false;
            scopeB.dispose();
            panelB.panel.remove();
            refreshStatus('B 组已关闭：scope B dispose；两个预览区均已释放');
        }
    });

    panels.append(panelA.panel, panelB.panel);
    container.appendChild(root);
    refreshStatus('两个预览区已就绪：相同内容在同一 target 内只保留一条物理规则');

    function cleanup() {
        try {
            scopeA.dispose();
        } catch {
            /* idempotent */
        }
        try {
            scopeB.dispose();
        } catch {
            /* idempotent */
        }
        if (root.parentNode) root.parentNode.removeChild(root);
    }

    return cleanup;
}
