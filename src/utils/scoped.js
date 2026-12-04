// Source counterpart of lib/utils/scoped.js (the runnable CommonJS build is
// what the package entry, tests and demo use). Same logic, ESM syntax.
import {ATRULE, RULE, DECLARATION} from './COMMON';

export function propertyKey(property) {
    const name = String(property == null ? '' : property).trim();
    if (name.slice(0, 2) === '--') {
        return name; // custom properties preserve case
    }
    return name.replace(/[A-Z]/g, (c) => c.toLowerCase()); // ordinary props: ASCII case-insensitive
}

export function isMediaPrelude(selectorText) {
    return /^@media(?=[\s(]|$)/i.test(String(selectorText == null ? '' : selectorText).trim());
}

export function normalizePath(path) {
    if (!Array.isArray(path)) return [];
    const out = [];
    for (const item of path) {
        const n = Number(item);
        if (!Number.isInteger(n) || n < 0) return null;
        out.push(n);
    }
    return out;
}

export function scopePath(scope) {
    return normalizePath(scope && scope.mediaPath);
}

export function mediaDirectKids(kids) {
    const out = [];
    (kids || []).forEach((node) => {
        if (node && node.type === ATRULE && node.hasBraceBegin && node.hasBraceEnd && isMediaPrelude(node.selector)) {
            out.push(node);
        }
    });
    return out;
}

export function scopeContextKey(path, selector) {
    return (Array.isArray(path) ? path.join('.') : '?') + '|' + String(selector == null ? '' : selector).trim();
}

export function resolveMediaPath(rules, path) {
    const normalized = normalizePath(path);
    if (normalized == null) {
        return {ok: false, error: 'mediaPath 必须是非负整数数组', atLevel: 0, available: 0};
    }
    let containerKids = rules || [];
    const chain = [];
    for (let level = 0; level < normalized.length; level++) {
        const blocks = mediaDirectKids(containerKids);
        const index = normalized[level];
        if (index >= blocks.length) {
            return {
                ok: false,
                error: '媒体分支定位失败：第 ' + (level + 1) + ' 级序号 ' + index + ' 不存在（当前容器只有 ' + blocks.length + ' 个完整 @media 块）',
                atLevel: level,
                available: blocks.length,
                path: normalized,
            };
        }
        const node = blocks[index];
        const mediaPath = normalized.slice(0, level + 1);
        chain.push({index, node, condition: String(node.selector || '').trim(), mediaPath});
        containerKids = node.kids || [];
    }
    return {ok: true, path: normalized, chain, containerKids};
}

export function branchTree(kids, basePath) {
    return mediaDirectKids(kids).map((node, i) => {
        const path = basePath.concat(i);
        return {
            path,
            index: i,
            condition: String(node.selector || '').trim(),
            node,
            children: branchTree(node.kids || [], path),
        };
    });
}

export function flattenBranches(tree, depth = 0, out = []) {
    (tree || []).forEach((branch) => {
        out.push({path: branch.path, condition: branch.condition, depth, index: branch.index});
        flattenBranches(branch.children, depth + 1, out);
    });
    return out;
}

export function inspectValue(rawValue) {
    const s = String(rawValue == null ? '' : rawValue);
    const n = s.length;
    let i = 0;
    let quote = null;
    let comment = false;
    let flagStart = -1;
    let flagEnd = -1;
    while (i < n) {
        const c = s.charAt(i);
        if (comment) {
            if (c === '*' && s.charAt(i + 1) === '/') { comment = false; i += 2; continue; }
            i++; continue;
        }
        if (quote) {
            if (c === '\\') { i += 2; continue; }
            if (c === quote) quote = null;
            i++; continue;
        }
        if (c === '"' || c === "'") { quote = c; i++; continue; }
        if (c === '/' && s.charAt(i + 1) === '*') { comment = true; i += 2; continue; }
        if (c === '!') {
            let j = i + 1;
            while (j < n && /\s/.test(s.charAt(j))) j++;
            if (/^important(?![\w-])/i.test(s.slice(j))) { flagStart = i; flagEnd = j + 'important'.length; }
            i++; continue;
        }
        i++;
    }
    if (flagStart < 0) return {important: false, value: s.trim()};
    return {important: true, value: (s.slice(0, flagStart) + s.slice(flagEnd)).trim()};
}

function ruleOrdinals(kids) {
    const map = new Map();
    let ord = -1;
    (kids || []).forEach((node) => {
        if (node && node.type === RULE && node.hasBraceBegin && node.hasBraceEnd) {
            ord++;
            map.set(node, ord);
        }
    });
    return map;
}

function declarationKeys(ruleNode) {
    const keys = new Set();
    (ruleNode.kids || []).forEach((d) => {
        if (d && d.type === DECLARATION && d.hasColon) keys.add(propertyKey(d.property));
    });
    return keys;
}

function findOwnedRuleNode(containerKids, selectorKey, ownedKeys) {
    const matches = [];
    const ordinals = ruleOrdinals(containerKids);
    (containerKids || []).forEach((node) => {
        if (node.type !== RULE || !node.hasBraceBegin || !node.hasBraceEnd) return;
        if (String(node.selector || '').trim() !== selectorKey) return;
        matches.push({node, ruleIndex: ordinals.get(node)});
    });
    if (!matches.length) return null;
    if (!ownedKeys || !ownedKeys.size) return null;
    for (let i = matches.length - 1; i >= 0; i--) {
        const keys = declarationKeys(matches[i].node);
        let all = true;
        ownedKeys.forEach((k) => { if (!keys.has(k)) all = false; });
        if (all) return matches[i];
    }
    return matches[matches.length - 1];
}

export function buildScopeModel(rules, scope, ownedKeys) {
    scope = scope || {};
    const selectorKey = String(scope.selector == null ? '' : scope.selector).trim();
    const path = normalizePath(scope.mediaPath);
    const branches = flattenBranches(branchTree(rules || [], []));
    if (path == null) {
        return {ok: false, error: 'mediaPath 必须是非负整数数组', branches, selector: selectorKey, path: []};
    }
    const resolved = resolveMediaPath(rules, path);
    if (!resolved.ok) {
        return {ok: false, error: resolved.error, atLevel: resolved.atLevel, available: resolved.available, branches, selector: selectorKey, path};
    }
    const ownedSet = ownedKeys ? new Set(ownedKeys) : new Set();
    const ownedMatch = findOwnedRuleNode(resolved.containerKids, selectorKey, ownedSet);
    const ownedNode = ownedMatch ? ownedMatch.node : null;

    const orderOf = new Map();
    let order = 0;
    (function tag(list) {
        (list || []).forEach((node) => {
            if (!node) return;
            if (node.type === DECLARATION) orderOf.set(node, order++);
            if (node.kids) tag(node.kids);
        });
    })(rules || []);

    const levels = [{mediaPath: [], condition: '整表（根部）', kids: rules || [], isRoot: true}];
    resolved.chain.forEach((c) => {
        levels.push({mediaPath: c.mediaPath.slice(), condition: c.condition, kids: c.node.kids || [], isRoot: false});
    });

    const byKey = new Map();
    const firstOrder = new Map();
    levels.forEach((level) => {
        const ordinals = ruleOrdinals(level.kids);
        level.kids.forEach((ruleNode) => {
            if (ruleNode.type !== RULE || !ruleNode.hasBraceBegin || !ruleNode.hasBraceEnd) return;
            if (String(ruleNode.selector || '').trim() !== selectorKey) return;
            const ruleIndex = ordinals.get(ruleNode);
            (ruleNode.kids || []).forEach((decl) => {
                if (decl.type !== DECLARATION || !decl.hasColon) return;
                const key = propertyKey(decl.property);
                const inspected = inspectValue(decl.value);
                const entry = {
                    key,
                    name: String(decl.property || '').trim(),
                    rawValue: decl.value == null ? '' : String(decl.value),
                    value: inspected.value,
                    important: inspected.important,
                    mediaPath: level.mediaPath.slice(),
                    mediaLabel: level.condition,
                    ruleIndex,
                    declId: decl.id,
                    ruleId: ruleNode.id,
                    order: orderOf.has(decl) ? orderOf.get(decl) : 0,
                    editorOwned: ruleNode === ownedNode,
                };
                if (!byKey.has(key)) byKey.set(key, []);
                byKey.get(key).push(entry);
                if (!firstOrder.has(key) || entry.order < firstOrder.get(key)) firstOrder.set(key, entry.order);
            });
        });
    });

    const rows = [];
    byKey.forEach((sources, key) => {
        const sorted = sources.slice().sort((a, b) => a.order - b.order);
        let winner = sorted[0];
        for (let i = 1; i < sorted.length; i++) {
            const candidate = sorted[i];
            if (candidate.important !== winner.important) {
                if (candidate.important) winner = candidate;
            } else if (candidate.order > winner.order) {
                winner = candidate;
            }
        }
        let local = null;
        for (const s of sorted) { if (s.editorOwned) { local = s; break; } }
        rows.push({
            key,
            name: winner.name,
            sources: sorted,
            effective: {value: winner.value, important: winner.important, source: winner},
            local,
        });
    });
    rows.sort((a, b) => firstOrder.get(a.key) - firstOrder.get(b.key));

    return {
        ok: true,
        selector: selectorKey,
        path,
        branches,
        chain: resolved.chain,
        rows,
        ownedRule: ownedMatch ? {ruleIndex: ownedMatch.ruleIndex, ruleId: ownedNode.id} : null,
        contextLabel: path.length ? resolved.chain[resolved.chain.length - 1].condition : '整表（根部）',
    };
}

export function scanCssBlocks(css) {
    const s = String(css == null ? '' : css);
    const n = s.length;
    const root = {prelude: '', open: -1, close: n, complete: true, children: [], parent: null, isRoot: true};
    const stack = [root];
    let preludeStart = 0;
    let quote = null;
    let comment = false;
    for (let i = 0; i < n; i++) {
        const c = s.charAt(i);
        if (comment) {
            if (c === '*' && s.charAt(i + 1) === '/') { comment = false; i++; }
            continue;
        }
        if (quote) {
            if (c === '\\') { i++; continue; }
            if (c === quote) quote = null;
            continue;
        }
        if (c === '"' || c === "'") { quote = c; continue; }
        if (c === '/' && s.charAt(i + 1) === '*') { comment = true; i++; continue; }
        if (c === ';') { preludeStart = i + 1; continue; }
        if (c === '{') {
            const frame = stack[stack.length - 1];
            const block = {prelude: s.slice(preludeStart, i), open: i, close: -1, complete: false, children: [], parent: frame};
            frame.children.push(block);
            stack.push(block);
            preludeStart = i + 1;
            continue;
        }
        if (c === '}') {
            if (stack.length > 1) {
                const closed = stack.pop();
                closed.close = i;
                closed.complete = true;
            }
            preludeStart = i + 1;
        }
    }
    return {root, text: s};
}

export function locateContextFrame(css, path) {
    const normalized = normalizePath(path);
    if (normalized == null) return {ok: false, error: 'bad path'};
    const scanned = scanCssBlocks(css);
    let frame = scanned.root;
    for (let level = 0; level < normalized.length; level++) {
        const blocks = frame.children.filter((b) => b.complete && isMediaPrelude(b.prelude));
        const index = normalized[level];
        if (index >= blocks.length) {
            return {ok: false, error: 'mediaPath out of range at level ' + level + ' (' + index + '/' + blocks.length + ')'};
        }
        frame = blocks[index];
    }
    return {ok: true, frame, path: normalized, scanned};
}

export function buildOwnedBlock(selector, decls) {
    const sel = String(selector == null ? '' : selector).trim();
    const lines = (decls || []).map((d) => {
        const name = String(d.name == null ? d.key : d.name).trim();
        const value = String(d.value == null ? '' : d.value).trim();
        let line = '  ' + name + ': ' + value;
        if (d.important) line += ' !important';
        return line + ';';
    });
    return '\n' + sel + ' {\n' + lines.join('\n') + '\n}\n';
}

const CANONICAL_LINE = /^  ([^\s:][^:]*): ([\s\S]*);$/;

export function parseCanonicalBody(body) {
    const lines = String(body).split('\n');
    if (lines.length < 3 || lines[0] !== '' || lines[lines.length - 1] !== '') return null;
    const decls = [];
    for (let i = 1; i < lines.length - 1; i++) {
        const m = lines[i].match(CANONICAL_LINE);
        if (!m) return null;
        const name = m[1].trim();
        let rest = m[2];
        let important = false;
        const impMatch = rest.match(/^(.*?)\s*!important$/i);
        if (impMatch) { important = true; rest = impMatch[1]; }
        decls.push({key: propertyKey(name), name, value: rest.trim(), important});
    }
    return decls;
}

export function findOwnedBlock(css, scope, knownDecls) {
    const selectorKey = String(scope.selector == null ? '' : scope.selector).trim();
    const located = locateContextFrame(css, scope.mediaPath);
    if (!located.ok) return null;
    const frame = located.frame;
    if (knownDecls === null) return null;
    const candidates = frame.children.filter((b) => b.complete && String(b.prelude || '').trim() === selectorKey);
    const wantKeys = Array.isArray(knownDecls) ? knownDecls.map((d) => d.key) : null;
    for (let i = candidates.length - 1; i >= 0; i--) {
        const b = candidates[i];
        const decls = parseCanonicalBody(css.slice(b.open + 1, b.close));
        if (!decls) continue;
        if (wantKeys) {
            if (decls.length !== wantKeys.length) continue;
            let signatureOk = true;
            for (let k = 0; k < decls.length; k++) {
                if (decls[k].key !== wantKeys[k] || (knownDecls[k] && knownDecls[k].name && decls[k].name !== knownDecls[k].name)) {
                    signatureOk = false; break;
                }
            }
            if (!signatureOk) continue;
        }
        const prefixLen = 1 + selectorKey.length + 2;
        const t0 = b.open - (prefixLen - 1);
        const t1 = b.close + 2;
        const text = css.slice(t0, t1);
        if (text === buildOwnedBlock(selectorKey, decls)) {
            return {t0, t1, decls, block: b, text};
        }
    }
    return null;
}

export function applyScopeUpsert(css, scope, entry, knownDecls) {
    css = String(css == null ? '' : css);
    const selectorKey = String(scope && scope.selector == null ? '' : scope.selector).trim();
    const path = normalizePath(scope && scope.mediaPath);
    if (path == null) return {ok: false, error: 'bad mediaPath'};
    const name = String(entry.name == null ? (entry.key || '') : entry.name).trim();
    const key = entry.key || propertyKey(name);
    const value = String(entry.value == null ? '' : entry.value).trim();
    const important = !!entry.important;

    const existing = findOwnedBlock(css, {selector: selectorKey, mediaPath: path}, knownDecls);
    if (existing) {
        const decls = existing.decls.slice();
        let idx = -1;
        for (let i = 0; i < decls.length; i++) if (decls[i].key === key) { idx = i; break; }
        const nextDecl = {key, name: name || (idx >= 0 ? decls[idx].name : key), value, important};
        if (idx >= 0) { nextDecl.name = decls[idx].name; decls[idx] = nextDecl; }
        else decls.push(nextDecl);
        return {ok: true, css: css.slice(0, existing.t0) + buildOwnedBlock(selectorKey, decls) + css.slice(existing.t1), decls};
    }
    const located = locateContextFrame(css, path);
    if (!located.ok) return {ok: false, error: located.error};
    const decls = [{key, name: name || key, value, important}];
    const blockText = buildOwnedBlock(selectorKey, decls);
    const insertAt = path.length === 0 ? css.length : located.frame.close;
    return {ok: true, css: css.slice(0, insertAt) + blockText + css.slice(insertAt), decls};
}

export function applyScopeRemove(css, scope, key, knownDecls) {
    css = String(css == null ? '' : css);
    const selectorKey = String(scope && scope.selector == null ? '' : scope.selector).trim();
    const path = normalizePath(scope && scope.mediaPath);
    if (path == null) return {ok: false, error: 'bad mediaPath'};
    const existing = findOwnedBlock(css, {selector: selectorKey, mediaPath: path}, knownDecls);
    if (!existing) return {ok: true, css, decls: [], removed: false};
    const decls = existing.decls.filter((d) => d.key !== key);
    if (decls.length === 0) {
        return {ok: true, css: css.slice(0, existing.t0) + css.slice(existing.t1), decls: [], removed: true};
    }
    return {ok: true, css: css.slice(0, existing.t0) + buildOwnedBlock(selectorKey, decls) + css.slice(existing.t1), decls, removed: true};
}

export function readOwnedDecls(css, scope) {
    const existing = findOwnedBlock(css, scope);
    return existing ? existing.decls : null;
}

export default {
    propertyKey, isMediaPrelude, normalizePath, scopePath, mediaDirectKids, scopeContextKey,
    resolveMediaPath, branchTree, flattenBranches, inspectValue, buildScopeModel,
    scanCssBlocks, locateContextFrame, buildOwnedBlock, parseCanonicalBody, findOwnedBlock,
    applyScopeUpsert, applyScopeRemove, readOwnedDecls,
};
