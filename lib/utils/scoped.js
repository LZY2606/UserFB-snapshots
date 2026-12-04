"use strict";

/*
 * Scoped media-context editing for StyleEditor.
 *
 * A "scope" is a single selector (matched verbatim after trimming) plus a
 * mediaPath: the zero-based positions of complete-brace `@media` blocks among
 * the direct children of each container along the path. An empty path is the
 * whole stylesheet (the root container).
 *
 * This module is deliberately framework-free:
 *   - buildScopeModel() reads the parsed tree produced by the existing
 *     parse/identify/analyze pipeline and collects the declarations a context
 *     can inherit, merged with the task's !important-then-source-order rule.
 *   - the *apply* helpers perform precise, reversible text surgery for the
 *     single editor-owned rule per context+selector. They locate containers
 *     with a small brace scanner that respects strings and comments, so the
 *     rest of the author source (comments, CRLF, unknown at-rules, strings)
 *     is never re-serialized through the tree.
 */

var COMMON = require('./COMMON');

// ---------------------------------------------------------------------------------------------------------------------
// Property keys
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Canonical key for a declaration property. Ordinary CSS property names are
 * compared ASCII case-insensitively; `--` custom properties keep their case.
 */
function propertyKey(property) {
  var name = String(property == null ? '' : property).trim();
  if (name.slice(0, 2) === '--') {
    return name;
  }
  return name.replace(/[A-Z]/g, function (c) { return c.toLowerCase(); });
}

// ---------------------------------------------------------------------------------------------------------------------
// Media path location over the parsed tree
// ---------------------------------------------------------------------------------------------------------------------

function isMediaPrelude(selectorText) {
  return /^@media(?=[\s(]|$)/i.test(String(selectorText == null ? '' : selectorText).trim());
}

function normalizePath(path) {
  if (!Array.isArray(path)) return [];
  var out = [];
  for (var i = 0; i < path.length; i++) {
    var n = Number(path[i]);
    if (!Number.isInteger(n) || n < 0) return null; // invalid path shape
    out.push(n);
  }
  return out;
}

/**
 * Read and normalize the mediaPath carried by a `scope` prop.
 */
function scopePath(scope) {
  return normalizePath(scope && scope.mediaPath);
}

/**
 * Build the scope descriptor passed to the model/surgery helpers. The
 * `mediaPath` key is defined here so the component layer stays agnostic of the
 * wire shape.
 */
function scopeDescriptor(selector, path) {
  return {
    selector: String(selector == null ? '' : selector),
    mediaPath: normalizePath(path) || []
  };
}

/**
 * Direct children of `kids` that are complete-brace `@media` blocks, in source
 * order. Indexing is positional: two blocks with identical condition text are
 * still two entries. @supports / @layer / @container / @import etc. are ignored.
 */
function mediaDirectKids(kids) {
  var out = [];
  (kids || []).forEach(function (node) {
    if (node && node.type === COMMON.ATRULE && node.hasBraceBegin && node.hasBraceEnd && isMediaPrelude(node.selector)) {
      out.push(node);
    }
  });
  return out;
}

function scopeContextKey(path, selector) {
  return (Array.isArray(path) ? path.join('.') : '?') + '|' + String(selector == null ? '' : selector).trim();
}

/**
 * Resolve a mediaPath against an analyzed rule tree.
 * Returns { ok:true, path, chain:[{index,node,condition,mediaPath}], containerKids }
 * or { ok:false, error, atLevel, available }.
 * On failure the caller must show a location error and must NOT fall back to root.
 */
function resolveMediaPath(rules, path) {
  var normalized = normalizePath(path);
  if (normalized == null) {
    return { ok: false, error: 'mediaPath 必须是非负整数数组', atLevel: 0, available: 0 };
  }

  var containerKids = rules || [];
  var chain = [];

  for (var level = 0; level < normalized.length; level++) {
    var blocks = mediaDirectKids(containerKids);
    var index = normalized[level];
    if (index >= blocks.length) {
      return {
        ok: false,
        error: '媒体分支定位失败：第 ' + (level + 1) + ' 级序号 ' + index + ' 不存在（当前容器只有 ' + blocks.length + ' 个完整 @media 块）',
        atLevel: level,
        available: blocks.length,
        path: normalized
      };
    }
    var node = blocks[index];
    var mediaPath = normalized.slice(0, level + 1);
    chain.push({ index: index, node: node, condition: String(node.selector || '').trim(), mediaPath: mediaPath });
    containerKids = node.kids || [];
  }

  return { ok: true, path: normalized, chain: chain, containerKids: containerKids };
}

/**
 * Tree of every reachable media branch (for the page switcher).
 */
function branchTree(kids, basePath) {
  return mediaDirectKids(kids).map(function (node, i) {
    var path = basePath.concat(i);
    return {
      path: path,
      index: i,
      condition: String(node.selector || '').trim(),
      node: node,
      children: branchTree(node.kids || [], path)
    };
  });
}

function flattenBranches(tree, depth, out) {
  out = out || [];
  (tree || []).forEach(function (branch) {
    out.push({ path: branch.path, condition: branch.condition, depth: depth || 0, index: branch.index });
    flattenBranches(branch.children, (depth || 0) + 1, out);
  });
  return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Declaration value / !important handling
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Inspect a raw declaration value while ignoring `!` inside strings/comments.
 * Returns { important, value } where value is the value text with the
 * !important flag removed and surrounding whitespace trimmed. The original raw
 * text is always retained separately by callers.
 */
function inspectValue(rawValue) {
  var s = String(rawValue == null ? '' : rawValue);
  var n = s.length;
  var i = 0;
  var quote = null;
  var comment = false;
  var flagStart = -1;
  var flagEnd = -1;

  while (i < n) {
    var c = s.charAt(i);
    if (comment) {
      if (c === '*' && s.charAt(i + 1) === '/') { comment = false; i += 2; continue; }
      i++;
      continue;
    }
    if (quote) {
      if (c === '\\') { i += 2; continue; }
      if (c === quote) quote = null;
      i++;
      continue;
    }
    if (c === '"' || c === "'") { quote = c; i++; continue; }
    if (c === '/' && s.charAt(i + 1) === '*') { comment = true; i += 2; continue; }
    if (c === '!') {
      var j = i + 1;
      while (j < n && /\s/.test(s.charAt(j))) j++;
      if (/^important(?![\w-])/i.test(s.slice(j))) {
        flagStart = i;
        flagEnd = j + 'important'.length;
      }
      i++;
      continue;
    }
    i++;
  }

  if (flagStart < 0) {
    return { important: false, value: s.trim() };
  }
  var core = (s.slice(0, flagStart) + s.slice(flagEnd)).trim();
  return { important: true, value: core };
}

// ---------------------------------------------------------------------------------------------------------------------
// Scope model: inherited declarations + merged effective values
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Zero-based ordinal of each complete-brace ordinary style rule among the
 * direct kids of a container. (The container's @media blocks are type atrule
 * and are not counted; malformed rules without complete braces are not counted.)
 */
function ruleOrdinals(kids) {
  var map = new Map();
  var ord = -1;
  (kids || []).forEach(function (node) {
    if (node && node.type === COMMON.RULE && node.hasBraceBegin && node.hasBraceEnd) {
      ord++;
      map.set(node, ord);
    }
  });
  return map;
}

function declarationKeys(ruleNode) {
  var keys = new Set();
  (ruleNode.kids || []).forEach(function (d) {
    if (d && d.type === COMMON.DECLARATION && d.hasColon) keys.add(propertyKey(d.property));
  });
  return keys;
}

/**
 * Find the editor-owned rule node inside the resolved target container.
 * `ownedKeys` are the property keys currently owned by this context (from the
 * component ledger). We prefer the matching rule that contains every owned key;
 * otherwise the last matching complete rule (our insertion point is the end of
 * the container). With no known ownership we return null so an author rule is
 * never labelled as the editor's.
 */
function findOwnedRuleNode(containerKids, selectorKey, ownedKeys) {
  var matches = [];
  var ordinals = ruleOrdinals(containerKids);
  (containerKids || []).forEach(function (node) {
    if (node.type !== COMMON.RULE || !node.hasBraceBegin || !node.hasBraceEnd) return;
    if (String(node.selector || '').trim() !== selectorKey) return;
    matches.push({ node: node, ruleIndex: ordinals.get(node) });
  });
  if (!matches.length) return null;
  if (!ownedKeys || !ownedKeys.size) return null;

  for (var i = matches.length - 1; i >= 0; i--) {
    var keys = declarationKeys(matches[i].node);
    var all = true;
    ownedKeys.forEach(function (k) { if (!keys.has(k)) all = false; });
    if (all) return matches[i];
  }
  return matches[matches.length - 1];
}

/**
 * Build the full read model for one scope.
 *
 * @param rules      analyzed tree (analyze/identify output)
 * @param scope      { selector: string, mediaPath: number[] }
 * @param ownedKeys  optional Set/array of keys owned by the editor in this context
 */
function buildScopeModel(rules, scope, ownedKeys) {
  scope = scope || {};
  var selectorRaw = scope.selector == null ? '' : String(scope.selector);
  var selectorKey = selectorRaw.trim();
  var path = normalizePath(scope.mediaPath);
  var branches = flattenBranches(branchTree(rules || [], []));

  if (path == null) {
    return { ok: false, error: 'mediaPath 必须是非负整数数组', branches: branches, selector: selectorKey, path: [] };
  }

  var resolved = resolveMediaPath(rules, path);
  if (!resolved.ok) {
    return { ok: false, error: resolved.error, atLevel: resolved.atLevel, available: resolved.available, branches: branches, selector: selectorKey, path: path };
  }

  var ownedSet = ownedKeys ? new Set(ownedKeys) : new Set();
  var ownedMatch = findOwnedRuleNode(resolved.containerKids, selectorKey, ownedSet);
  var ownedNode = ownedMatch ? ownedMatch.node : null;

  // Global document order of every declaration (DFS in tree order == source order).
  var orderOf = new Map();
  var order = 0;
  (function tag(list) {
    (list || []).forEach(function (node) {
      if (!node) return;
      if (node.type === COMMON.DECLARATION) orderOf.set(node, order++);
      if (node.kids) tag(node.kids);
    });
  })(rules || []);

  // The contributing containers are the root plus every ancestor media level
  // along the path (the target container is the last one). Other media siblings
  // and deeper branches are deliberately excluded.
  var levels = [{ mediaPath: [], condition: '整表（根部）', kids: rules || [], isRoot: true }];
  resolved.chain.forEach(function (c) {
    levels.push({ mediaPath: c.mediaPath.slice(), condition: c.condition, kids: c.node.kids || [], isRoot: false });
  });

  var byKey = new Map();
  var firstOrder = new Map();

  levels.forEach(function (level) {
    var ordinals = ruleOrdinals(level.kids);
    level.kids.forEach(function (ruleNode) {
      if (ruleNode.type !== COMMON.RULE || !ruleNode.hasBraceBegin || !ruleNode.hasBraceEnd) return;
      if (String(ruleNode.selector || '').trim() !== selectorKey) return;

      var ruleIndex = ordinals.get(ruleNode);
      (ruleNode.kids || []).forEach(function (decl) {
        if (decl.type !== COMMON.DECLARATION || !decl.hasColon) return;
        var key = propertyKey(decl.property);
        var inspected = inspectValue(decl.value);
        var entry = {
          key: key,
          name: String(decl.property || '').trim(),
          rawValue: decl.value == null ? '' : String(decl.value),
          value: inspected.value,
          important: inspected.important,
          mediaPath: level.mediaPath.slice(),
          mediaLabel: level.condition,
          ruleIndex: ruleIndex,
          declId: decl.id,
          ruleId: ruleNode.id,
          order: orderOf.has(decl) ? orderOf.get(decl) : 0,
          editorOwned: ruleNode === ownedNode
        };
        if (!byKey.has(key)) byKey.set(key, []);
        byKey.get(key).push(entry);
        if (!firstOrder.has(key) || entry.order < firstOrder.get(key)) firstOrder.set(key, entry.order);
      });
    });
  });

  var rows = [];
  byKey.forEach(function (sources, key) {
    var sorted = sources.slice().sort(function (a, b) { return a.order - b.order; });
    // Merge: !important first, then the later declaration in source order.
    var winner = sorted[0];
    for (var i = 1; i < sorted.length; i++) {
      var candidate = sorted[i];
      if (candidate.important !== winner.important) {
        if (candidate.important) winner = candidate;
      } else if (candidate.order > winner.order) {
        winner = candidate;
      }
    }
    var local = null;
    for (var j = 0; j < sorted.length; j++) {
      if (sorted[j].editorOwned) { local = sorted[j]; break; }
    }
    rows.push({
      key: key,
      name: winner.name,
      sources: sorted,
      effective: { value: winner.value, important: winner.important, source: winner },
      local: local
    });
  });

  rows.sort(function (a, b) { return firstOrder.get(a.key) - firstOrder.get(b.key); });

  return {
    ok: true,
    selector: selectorKey,
    path: path,
    branches: branches,
    chain: resolved.chain,
    rows: rows,
    ownedRule: ownedMatch ? { ruleIndex: ownedMatch.ruleIndex, ruleId: ownedNode.id } : null,
    contextLabel: path.length ? resolved.chain[resolved.chain.length - 1].condition : '整表（根部）'
  };
}

// ---------------------------------------------------------------------------------------------------------------------
// Lightweight brace scanner for precise text surgery
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Scan CSS into a block tree with character ranges. Strings and comments are
 * respected so braces inside them do not count.
 *
 * frame = { prelude, open, close, complete, children, parent }
 * The returned root frame represents the whole stylesheet; its children are the
 * top-level brace blocks.
 */
function scanCssBlocks(css) {
  var s = String(css == null ? '' : css);
  var n = s.length;
  var root = { prelude: '', open: -1, close: n, complete: true, children: [], parent: null, isRoot: true };
  var stack = [root];
  var preludeStart = 0;
  var quote = null;
  var comment = false;

  for (var i = 0; i < n; i++) {
    var c = s.charAt(i);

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

    if (c === ';') {
      // A statement boundary (e.g. @import "x"; or a declaration) ends the
      // current header segment for the next block prelude.
      preludeStart = i + 1;
      continue;
    }

    if (c === '{') {
      var frame = stack[stack.length - 1];
      var block = {
        prelude: s.slice(preludeStart, i),
        open: i,
        close: -1,
        complete: false,
        children: [],
        parent: frame
      };
      frame.children.push(block);
      stack.push(block);
      preludeStart = i + 1;
      continue;
    }

    if (c === '}') {
      if (stack.length > 1) {
        var closed = stack.pop();
        closed.close = i;
        closed.complete = true;
      }
      preludeStart = i + 1;
    }
  }

  return { root: root, text: s };
}

/**
 * Locate the target container frame for a path using the text scanner.
 * Returns { ok, frame, path } where frame is the media block (with close index)
 * or the root frame for an empty path.
 */
function locateContextFrame(css, path) {
  var normalized = normalizePath(path);
  if (normalized == null) return { ok: false, error: 'bad path' };
  var scanned = scanCssBlocks(css);
  var frame = scanned.root;

  for (var level = 0; level < normalized.length; level++) {
    // Scanner blocks carry ranges; filter directly by the same media rule as
    // the tree resolver (complete-brace @media blocks, positional indexing).
    var blocks = frame.children.filter(function (b) {
      return b.complete && isMediaPrelude(b.prelude);
    });
    var index = normalized[level];
    if (index >= blocks.length) {
      return { ok: false, error: 'mediaPath out of range at level ' + level + ' (' + index + '/' + blocks.length + ')' };
    }
    frame = blocks[index];
  }
  return { ok: true, frame: frame, path: normalized, scanned: scanned };
}

// ---------------------------------------------------------------------------------------------------------------------
// Canonical editor-owned rule serialization
// ---------------------------------------------------------------------------------------------------------------------

/**
 * The one and only format used for editor-owned rules:
 *   \n.selector {\n  prop: value[ !important];\n...\n}\n
 */
function buildOwnedBlock(selector, decls) {
  var sel = String(selector == null ? '' : selector).trim();
  var lines = (decls || []).map(function (d) {
    var name = String(d.name == null ? d.key : d.name).trim();
    var value = String(d.value == null ? '' : d.value).trim();
    var line = '  ' + name + ': ' + value;
    if (d.important) line += ' !important';
    return line + ';';
  });
  return '\n' + sel + ' {\n' + lines.join('\n') + '\n}\n';
}

var CANONICAL_LINE = /^  ([^\s:][^:]*): ([\s\S]*);$/;

/**
 * Parse the body of a canonical owned block back into decls. Returns null when
 * the body is not in the editor's canonical shape (so we never claim an
 * arbitrary author rule as ours without ledger confirmation).
 */
function parseCanonicalBody(body) {
  var lines = String(body).split('\n');
  // body is expected to start with '\n' and end with '\n' (between the braces)
  if (lines.length < 3 || lines[0] !== '' || lines[lines.length - 1] !== '') return null;
  var decls = [];
  for (var i = 1; i < lines.length - 1; i++) {
    var line = lines[i];
    var m = line.match(CANONICAL_LINE);
    if (!m) return null;
    var name = m[1].trim();
    var rest = m[2];
    var important = false;
    var impMatch = rest.match(/^(.*?)\s*!important$/i);
    if (impMatch) { important = true; rest = impMatch[1]; }
    decls.push({ key: propertyKey(name), name: name, value: rest.trim(), important: important });
  }
  return decls;
}

/**
 * Find the editor-owned block for a context+selector in raw CSS.
 *
 * `knownDecls` ties recognition to the component's ownership ledger:
 *   - undefined: infer from the canonical shape (standalone callers/tests);
 *   - null:      no editor block is known -> never adopt an author lookalike;
 *   - array:     the ledger's declarations; select the canonical block whose
 *                key/name sequence matches (values may have drifted via tree
 *                edits).
 * Returns { t0, t1, decls, block } or null. t0/t1 are the exact span of the
 * canonical template (including its leading and trailing newlines).
 */
function findOwnedBlock(css, scope, knownDecls) {
  var selectorKey = String(scope.selector == null ? '' : scope.selector).trim();
  var located = locateContextFrame(css, scope.mediaPath);
  if (!located.ok) return null;
  var frame = located.frame;

  if (knownDecls === null) return null;

  var candidates = frame.children.filter(function (b) {
    return b.complete && String(b.prelude || '').trim() === selectorKey;
  });

  var wantKeys = null;
  if (Array.isArray(knownDecls)) {
    wantKeys = knownDecls.map(function (d) { return d.key; });
  }

  for (var i = candidates.length - 1; i >= 0; i--) {
    var b = candidates[i];
    var body = css.slice(b.open + 1, b.close);
    var decls = parseCanonicalBody(body);
    if (!decls) continue;

    if (wantKeys) {
      if (decls.length !== wantKeys.length) continue;
      var signatureOk = true;
      for (var k = 0; k < decls.length; k++) {
        if (decls[k].key !== wantKeys[k] || (knownDecls[k] && knownDecls[k].name && decls[k].name !== knownDecls[k].name)) {
          signatureOk = false;
          break;
        }
      }
      if (!signatureOk) continue;
    }

    // Coordinate map between the canonical template and the scanned braces.
    var prefixLen = 1 + selectorKey.length + 2; // '\n' + selector + ' ' + '{' -> '{' offset
    var t0 = b.open - (prefixLen - 1); // index of the template's leading '\n'
    var t1 = b.close + 2;               // '}' at b.close, then the template's trailing '\n'
    var text = css.slice(t0, t1);
    var rebuilt = buildOwnedBlock(selectorKey, decls);
    if (text === rebuilt) {
      return { t0: t0, t1: t1, decls: decls, block: b, text: text };
    }
  }
  return null;
}

/**
 * Create or update one local override property for a context+selector.
 * `entry` = { key?, name, value, important }.
 * `knownDecls` is the ledger state for this context (see findOwnedBlock).
 * Returns { ok, css, decls } or { ok:false, error }.
 */
function applyScopeUpsert(css, scope, entry, knownDecls) {
  css = String(css == null ? '' : css);
  var selectorKey = String(scope && scope.selector == null ? '' : scope.selector).trim();
  var path = normalizePath(scope && scope.mediaPath);
  if (path == null) return { ok: false, error: 'bad mediaPath' };

  var name = String(entry.name == null ? (entry.key || '') : entry.name).trim();
  var key = entry.key || propertyKey(name);
  var value = String(entry.value == null ? '' : entry.value).trim();
  var important = !!entry.important;

  var existing = findOwnedBlock(css, { selector: selectorKey, mediaPath: path }, knownDecls);
  var decls;
  var nextCss;

  if (existing) {
    decls = existing.decls.slice();
    var idx = -1;
    for (var i = 0; i < decls.length; i++) {
      if (decls[i].key === key) { idx = i; break; }
    }
    var nextDecl = { key: key, name: name || (idx >= 0 ? decls[idx].name : key), value: value, important: important };
    if (idx >= 0) {
      // Keep the original property spelling when updating the same key.
      nextDecl.name = decls[idx].name;
      decls[idx] = nextDecl;
    } else {
      decls.push(nextDecl);
    }
    var newText = buildOwnedBlock(selectorKey, decls);
    nextCss = css.slice(0, existing.t0) + newText + css.slice(existing.t1);
    return { ok: true, css: nextCss, decls: decls };
  }

  var located = locateContextFrame(css, path);
  if (!located.ok) return { ok: false, error: located.error };
  decls = [{ key: key, name: name || key, value: value, important: important }];
  var blockText = buildOwnedBlock(selectorKey, decls);

  var insertAt;
  if (path.length === 0) {
    insertAt = css.length; // root: end of file
  } else {
    insertAt = located.frame.close; // just before the target media block's closing brace
  }
  nextCss = css.slice(0, insertAt) + blockText + css.slice(insertAt);
  return { ok: true, css: nextCss, decls: decls };
}

/**
 * Withdraw one override property. Removes just that declaration; when it was the
 * last owned declaration, removes the whole editor rule together with the exact
 * newlines the editor added (pure inverse splice -> byte restoration).
 */
function applyScopeRemove(css, scope, key, knownDecls) {
  css = String(css == null ? '' : css);
  var selectorKey = String(scope && scope.selector == null ? '' : scope.selector).trim();
  var path = normalizePath(scope && scope.mediaPath);
  if (path == null) return { ok: false, error: 'bad mediaPath' };

  var existing = findOwnedBlock(css, { selector: selectorKey, mediaPath: path }, knownDecls);
  if (!existing) {
    return { ok: true, css: css, decls: [], removed: false };
  }

  var decls = existing.decls.filter(function (d) { return d.key !== key; });
  if (decls.length === 0) {
    var restored = css.slice(0, existing.t0) + css.slice(existing.t1);
    return { ok: true, css: restored, decls: [], removed: true };
  }

  var newText = buildOwnedBlock(selectorKey, decls);
  var nextCss = css.slice(0, existing.t0) + newText + css.slice(existing.t1);
  return { ok: true, css: nextCss, decls: decls, removed: true };
}

/**
 * Read the current editor-owned declarations for a context (null when absent).
 */
function readOwnedDecls(css, scope) {
  var existing = findOwnedBlock(css, scope);
  return existing ? existing.decls : null;
}

module.exports = {
  propertyKey: propertyKey,
  isMediaPrelude: isMediaPrelude,
  normalizePath: normalizePath,
  scopePath: scopePath,
  scopeDescriptor: scopeDescriptor,
  mediaDirectKids: mediaDirectKids,
  scopeContextKey: scopeContextKey,
  resolveMediaPath: resolveMediaPath,
  branchTree: branchTree,
  flattenBranches: flattenBranches,
  inspectValue: inspectValue,
  buildScopeModel: buildScopeModel,
  scanCssBlocks: scanCssBlocks,
  locateContextFrame: locateContextFrame,
  buildOwnedBlock: buildOwnedBlock,
  parseCanonicalBody: parseCanonicalBody,
  findOwnedBlock: findOwnedBlock,
  applyScopeUpsert: applyScopeUpsert,
  applyScopeRemove: applyScopeRemove,
  readOwnedDecls: readOwnedDecls
};
