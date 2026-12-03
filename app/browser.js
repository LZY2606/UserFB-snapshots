import { createAppInstance, rows } from './session.js';
import { createPreview } from './preview.js';

// Build the expandable source tree for one trace node. Every node is a
// <details> whose summary carries the key, selected count and the exact
// resource the production resolver used; the node's own finished text and
// its nested children are rendered in the body. Misses show null sources.
function renderTraceNode(node) {
  const details = document.createElement('details');
  details.className = 'trace-node';
  details.open = true;

  const summary = document.createElement('summary');
  summary.className = 'trace-head';

  const key = document.createElement('code');
  key.className = 'trace-key';
  key.textContent = node.key;
  summary.appendChild(key);

  if (node.count !== null && node.count !== undefined) {
    const count = document.createElement('span');
    count.className = 'trace-count';
    count.textContent = `count=${node.count}`;
    summary.appendChild(count);
  }

  const source = document.createElement('span');
  if (node.usedLng === null) {
    source.className = 'trace-source trace-miss';
    source.textContent = '未命中资源（沿用 i18next 回退正文）';
  } else {
    source.className = 'trace-source';
    source.textContent = `${node.usedLng} / ${node.usedNS} · ${node.exactUsedKey}`;
  }
  summary.appendChild(source);
  details.appendChild(summary);

  const text = document.createElement('div');
  text.className = 'trace-text';
  text.textContent = node.text;
  details.appendChild(text);

  if (node.children.length > 0) {
    const children = document.createElement('div');
    children.className = 'trace-children';
    node.children.forEach((child) => children.appendChild(renderTraceNode(child)));
    details.appendChild(children);
  }

  return details;
}

// Replace the whole preview in one synchronous update: body text, source
// trees and the recomputed-row markers all come from the same snapshot/edit
// result. changedIds marks the rows that were actually re-translated.
export function renderSnapshot(container, snapshot, changedIds = []) {
  const changed = new Set(changedIds);
  const cards = snapshot.map((row) => {
    const card = document.createElement('article');
    card.className = `row-card${changed.has(row.id) ? ' is-changed' : ''}`;

    const head = document.createElement('header');
    head.className = 'row-head';
    const id = document.createElement('code');
    id.className = 'row-id';
    id.textContent = row.id;
    head.appendChild(id);

    if (changed.has(row.id)) {
      const badge = document.createElement('span');
      badge.className = 'changed-badge';
      badge.textContent = '本次重算';
      head.appendChild(badge);
    }
    card.appendChild(head);

    const body = document.createElement('div');
    body.className = 'row-text';
    body.textContent = row.text;
    card.appendChild(body);

    const treeWrap = document.createElement('div');
    treeWrap.className = 'trace-tree';
    if (row.trace) treeWrap.appendChild(renderTraceNode(row.trace));
    card.appendChild(treeWrap);

    return card;
  });
  container.replaceChildren(...cards);
}

export function mountEditor(i18n, rowList, form, container, status) {
  const preview = createPreview(i18n, rowList);

  const setStatus = (message) => {
    if (status) status.textContent = message;
  };

  renderSnapshot(container, preview.snapshot(), []);
  setStatus(`已载入 ${rowList.length} 行预览`);

  form.addEventListener('submit', (event) => {
    event.preventDefault();
    const data = Object.fromEntries(new FormData(form));
    const { changed, snapshot } = preview.edit({
      lng: data.lng,
      ns: data.ns,
      key: data.key,
      value: data.value,
    });
    // Same update cycle: texts, trees and markers are replaced together.
    renderSnapshot(container, snapshot, changed);
    setStatus(
      changed.length > 0
        ? `本次重算 ${changed.length} 行：${changed.join('、')}`
        : '没有预览行依赖该候选资源，未重译任何行',
    );
  });

  return preview;
}

if (typeof document !== 'undefined') {
  const i18n = await createAppInstance();
  mountEditor(
    i18n,
    rows,
    document.querySelector('form'),
    document.querySelector('#preview'),
    document.querySelector('#status'),
  );
}
