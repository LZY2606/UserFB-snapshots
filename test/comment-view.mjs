const GAP = '…';

function makeView(h, html, comments) {
  const {document, Scribe, load} = h;
  const el = document.createElement('div');
  el.innerHTML = html;
  document.body.appendChild(el);
  const scribe = new Scribe(el, {undo: {enabled: true, manager: false, limit: 100, interval: 0}});
  const host = document.createElement('div');
  document.body.appendChild(host);
  const createCommentView = load('src/plugins/comment-view.js');
  const view = createCommentView(scribe, host, comments);
  return {document, scribe, host, view, el};
}

// Host text offsets count visible characters, one per ellipsis, one per BR
// and one newline between rendered paragraphs.
function locate(host, target) {
  function sizeOf(node) {
    if (node.nodeType === 3) return node.data.length;
    if (node.nodeType !== 1) return 0;
    if (node.hasAttribute('data-comment-gap') || node.nodeName === 'BR') return 1;
    let size = 0;
    for (const kid of node.childNodes) size += sizeOf(kid);
    return size;
  }
  let acc = 0;
  let result = null;
  function walk(el) {
    const kids = el.childNodes;
    for (let i = 0; i < kids.length; i++) {
      if (result) return;
      if (target === acc) { result = {node: el, offset: i}; return; }
      const kid = kids[i];
      const size = sizeOf(kid);
      if (target < acc + size) {
        if (kid.nodeType === 3) result = {node: kid, offset: target - acc};
        else walk(kid);
        return;
      }
      acc += size;
    }
    if (!result && target === acc) result = {node: el, offset: kids.length};
  }
  const kids = host.childNodes;
  for (let i = 0; i < kids.length; i++) {
    if (result) break;
    if (i > 0) {
      if (target === acc) { result = {node: host, offset: i}; break; }
      acc += 1;
    }
    if (target === acc) { result = {node: host, offset: i}; break; }
    const size = sizeOf(kids[i]);
    if (target < acc + size) { walk(kids[i]); break; }
    acc += size;
  }
  if (!result) result = {node: host, offset: kids.length};
  return result;
}

function selectHostRange(document, host, start, end) {
  const a = locate(host, start);
  const b = locate(host, end);
  const range = document.createRange();
  range.setStart(a.node, a.offset);
  range.setEnd(b.node, b.offset);
  const selection = document.getSelection();
  selection.removeAllRanges();
  selection.addRange(range);
  return range;
}

const SPEC_COMMENTS = [
  {id: 'L', body: 'left', from: 0, to: 2},
  {id: 'R', body: 'right', from: 6, to: 8}
];
const SPEC_HTML = '<p>ab<strong>HIDE</strong>cd</p>';
const SPEC_REPLACED = '<p>a<em>X</em><strong>HIDE</strong>d</p>';

const cases = [
  {
    name: 'projection',
    async run({check, createHost}) {
      const h = createHost();
      try {
        const {scribe, host, view, el} = makeView(h, SPEC_HTML, SPEC_COMMENTS);
        check(el.getAttribute('contenteditable') === 'false', 'source is not editable while mounted');
        check(host.textContent === '', 'nothing is shown before setActive');
        view.setActive(['L', 'R']);
        check(host.textContent === `ab${GAP}cd`, 'projection shows visible text with one ellipsis');
        const gaps = host.querySelectorAll('span[data-comment-gap]');
        check(gaps.length === 1, 'one gap for the contiguous hidden run');
        check(gaps[0].getAttribute('contenteditable') === 'false', 'gap is not editable');
        check(host.querySelector('strong') === null, 'fully hidden formatting is not projected');
        check(scribe.getContent() === SPEC_HTML, 'source document untouched by the projection');
        const snap = view.snapshot();
        check(snap.visibleText === `ab${GAP}cd`, 'snapshot visibleText includes the ellipsis');
        check(snap.html === SPEC_HTML, 'snapshot html is the full document');
        check(snap.comments.length === 2 && snap.comments[0].status === 'attached', 'snapshot comment status');
        check(snap.active.join(',') === 'L,R', 'snapshot active ids');
        view.setActive(['L']);
        check(host.textContent === `ab${GAP}`, 'single active comment');
        view.destroy();
        check(el.getAttribute('contenteditable') === 'true', 'destroy restores contenteditable');
        check(host.innerHTML === '', 'destroy empties the host');
      } finally {
        await h.close();
      }

      // Overlapping comments merge into one window.
      const h2 = createHost();
      try {
        const {host, view} = makeView(h2, '<p>abcdefgh</p>', [
          {id: 'A', body: 'a', from: 0, to: 4},
          {id: 'B', body: 'b', from: 2, to: 6}
        ]);
        view.setActive(['A', 'B']);
        check(host.textContent === `abcdef${GAP}`, 'overlapping comments merge into one window');
        check(host.querySelectorAll('span[data-comment-gap]').length === 1, 'merged window keeps one trailing gap');
        view.destroy();
      } finally {
        await h2.close();
      }

      // Visible formatting is preserved; fully hidden paragraphs are omitted.
      const h3 = createHost();
      try {
        const {host, view} = makeView(h3, '<p>a<strong>bc</strong>d</p><p>hidden</p>', [
          {id: 'A', body: 'a', from: 0, to: 4}
        ]);
        view.setActive(['A']);
        check(host.querySelectorAll('p').length === 1, 'fully hidden paragraph is omitted');
        const strong = host.querySelector('strong');
        check(strong && strong.textContent === 'bc', 'visible formatting is preserved');
        check(view.snapshot().visibleText === 'abcd', 'no separator for an omitted paragraph');
        view.destroy();
      } finally {
        await h3.close();
      }
    }
  },
  {
    name: 'editing',
    async run({check, createHost}) {
      // The spec example: replace `b…c` with `<em>X</em>`.
      const h = createHost();
      try {
        const {document, scribe, host, view, el} = makeView(h, SPEC_HTML, SPEC_COMMENTS);
        view.setActive(['L', 'R']);
        const strong = el.querySelector('strong');
        const range = selectHostRange(document, host, 1, 4);
        check(range.toString() === `b${GAP}c`, 'host range spans the ellipsis');
        check(view.replace(range, '<em>X</em>') === true, 'replace succeeds');
        check(scribe.getContent() === SPEC_REPLACED, 'only the selected visible characters are replaced');
        check(el.querySelector('strong') === strong, 'hidden strong keeps its identity');
        check(host.textContent === `aX${GAP}d`, 'projection rebuilt after replace');
        const snap = view.snapshot();
        check(snap.comments[0].from === 0 && snap.comments[0].to === 2, 'comment L absorbs the insertion');
        check(snap.comments[1].from === 6 && snap.comments[1].to === 7, 'comment R shifts with the deletion');
        view.destroy();
      } finally {
        await h.close();
      }

      // Replacing across a hidden link keeps the link node untouched.
      const h2 = createHost();
      try {
        const {document, scribe, host, view, el} = makeView(h2, '<p>xy<a href="/z">LINK</a>zw</p>', [
          {id: 'A', body: 'a', from: 0, to: 2},
          {id: 'B', body: 'b', from: 6, to: 8}
        ]);
        view.setActive(['A', 'B']);
        const link = el.querySelector('a');
        check(host.textContent === `xy${GAP}zw`, 'link hidden behind the gap');
        check(view.replace(selectHostRange(document, host, 1, 4), '<em>Q</em>') === true, 'replace across a hidden link');
        check(scribe.getContent() === '<p>x<em>Q</em><a href="/z">LINK</a>w</p>', 'hidden link preserved in the source');
        check(el.querySelector('a') === link && link.textContent === 'LINK', 'hidden link node identity preserved');
        check(host.textContent === `xQ${GAP}w`, 'projection after the hidden-link replace');
        view.destroy();
      } finally {
        await h2.close();
      }

      // Cross-paragraph fragments never delete the paragraph break.
      const h3 = createHost();
      try {
        const {document, scribe, host, view, el} = makeView(h3, '<p>abc</p><p>def</p>', [
          {id: 'A', body: 'a', from: 1, to: 6}
        ]);
        view.setActive(['A']);
        check(view.snapshot().visibleText === `${GAP}bc\nde${GAP}`, 'cross-paragraph projection');
        check(view.replace(selectHostRange(document, host, 2, 6), 'Q') === true, 'cross-paragraph replace');
        check(scribe.getContent() === '<p>abQ</p><p>f</p>', 'paragraph break is never deleted');
        check(el.querySelectorAll('p').length === 2, 'source paragraphs are not merged');
        view.destroy();
      } finally {
        await h3.close();
      }

      // Overlapping comments never delete the same source character twice.
      const h4 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h4, '<p>abcdefgh</p>', [
          {id: 'A', body: 'a', from: 0, to: 4},
          {id: 'B', body: 'b', from: 2, to: 6}
        ]);
        view.setActive(['A', 'B']);
        check(host.textContent === `abcdef${GAP}`, 'merged projection');
        check(view.replace(selectHostRange(document, host, 2, 4), 'Z') === true, 'replace inside the overlap');
        check(scribe.getContent() === '<p>abZefgh</p>', 'each character deleted exactly once');
        const snap = view.snapshot();
        check(snap.comments[0].from === 0 && snap.comments[0].to === 3, 'comment A adjusted');
        check(snap.comments[1].from === 2 && snap.comments[1].to === 5, 'comment B adjusted');
        view.destroy();
      } finally {
        await h4.close();
      }

      // Rejected replaces leave everything untouched.
      const h5 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h5, SPEC_HTML, SPEC_COMMENTS);
        view.setActive(['L', 'R']);
        const collapsed = document.createRange();
        collapsed.setStart(host.querySelector('p').firstChild, 1);
        collapsed.collapse(true);
        check(view.replace(collapsed, 'X') === false, 'collapsed range rejected');
        const gap = host.querySelector('span[data-comment-gap]');
        const gapRange = document.createRange();
        gapRange.setStartBefore(gap);
        gapRange.setEndAfter(gap);
        check(view.replace(gapRange, 'X') === false, 'ellipsis-only selection rejected');
        check(scribe.getContent() === SPEC_HTML, 'hidden text survives rejected replaces');
        const outside = document.createElement('div');
        outside.textContent = 'zz';
        document.body.appendChild(outside);
        const outRange = document.createRange();
        outRange.selectNodeContents(outside);
        check(view.replace(outRange, 'X') === false, 'range outside the host rejected');
        let blank = false;
        scribe.registerHTMLFormatter('sanitize', function (html) { return blank ? '' : html; });
        blank = true;
        check(view.replace(selectHostRange(document, host, 1, 4), 'X') === false, 'empty formatter result rejected');
        blank = false;
        check(scribe.getContent() === SPEC_HTML, 'source untouched after rejected replaces');
        check(host.textContent === `ab${GAP}cd`, 'projection untouched after rejected replaces');
        view.destroy();
      } finally {
        await h5.close();
      }

      // The insertion is formatted exactly once.
      const h6 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h6, SPEC_HTML, SPEC_COMMENTS);
        view.setActive(['L', 'R']);
        let formatted = 0;
        scribe.registerHTMLFormatter('sanitize', function (html) { formatted++; return html; });
        check(view.replace(selectHostRange(document, host, 1, 4), '<em>X</em>') === true, 'replace succeeds');
        check(formatted === 1, 'insertion formatted exactly once');
        view.destroy();
      } finally {
        await h6.close();
      }

      // An insertion exactly at a comment's end does not belong to it.
      const h8 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h8, '<p>abcd</p>', [
          {id: 'A', body: 'a', from: 0, to: 2},
          {id: 'B', body: 'b', from: 2, to: 4}
        ]);
        view.setActive(['A', 'B']);
        check(view.replace(selectHostRange(document, host, 2, 3), 'X') === true, 'replace right after comment A');
        check(scribe.getContent() === '<p>abXd</p>', 'source after the boundary replace');
        const snap = view.snapshot();
        check(snap.comments[0].from === 0 && snap.comments[0].to === 2, 'insertion at the end is not absorbed');
        check(snap.comments[1].from === 2 && snap.comments[1].to === 4, 'insertion at the start is absorbed');
        view.destroy();
      } finally {
        await h8.close();
      }

      // Emptied comments keep their id/body, collapse to a point and never
      // absorb later insertions (right affinity).
      const h7 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h7, '<p>abcdef</p>', [
          {id: 'A', body: 'a', from: 0, to: 2},
          {id: 'B', body: 'b', from: 2, to: 4},
          {id: 'C', body: 'c', from: 4, to: 6}
        ]);
        view.setActive(['A', 'B', 'C']);
        check(view.replace(selectHostRange(document, host, 1, 4), 'X') === true, 'first replace');
        let snap = view.snapshot();
        check(snap.comments[1].status === 'empty' && snap.comments[1].from === 2 && snap.comments[1].to === 2,
          'deleted comment collapses to an empty anchor');
        check(snap.comments[1].body === 'b', 'empty comment keeps its body');
        check(scribe.getContent() === '<p>aXef</p>', 'source after the first replace');
        check(view.replace(selectHostRange(document, host, 1, 2), 'Q') === true, 'second replace');
        snap = view.snapshot();
        check(snap.comments[1].status === 'empty' && snap.comments[1].from === 2 && snap.comments[1].to === 2,
          'empty anchor moves to the end of the insertion and stays empty');
        check(scribe.getContent() === '<p>aQef</p>', 'empty comment does not absorb the insertion');
        view.destroy();
      } finally {
        await h7.close();
      }
    }
  },
  {
    name: 'selection',
    async run({check, createHost}) {
      // The cursor lands right after the inserted content.
      const h = createHost();
      try {
        const {document, host, view} = makeView(h, SPEC_HTML, SPEC_COMMENTS);
        view.setActive(['L', 'R']);
        view.replace(selectHostRange(document, host, 1, 4), '<em>X</em>');
        const selection = document.getSelection();
        const p = host.querySelector('p');
        check(selection.isCollapsed, 'cursor collapsed after replace');
        check(selection.anchorNode === p && selection.anchorOffset === 2, 'cursor right after the inserted content');
        view.destroy();
      } finally {
        await h.close();
      }

      // A cursor landing inside a new gap snaps to its left boundary.
      const h2 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h2, SPEC_HTML, [
          {id: 'L', body: 'l', from: 0, to: 2}
        ]);
        view.setActive(['L']);
        check(host.textContent === `ab${GAP}`, 'projection before replace');
        view.replace(selectHostRange(document, host, 1, 2), 'XY');
        check(scribe.getTextContent() === 'aXYHIDEcd', 'insertion before the hidden run');
        check(host.textContent === `aXY${GAP}`, 'projection after replace');
        const selection = document.getSelection();
        const p = host.querySelector('p');
        check(selection.isCollapsed && selection.anchorNode === p && selection.anchorOffset === 2,
          'cursor snaps to the gap left boundary');
        view.destroy();
      } finally {
        await h2.close();
      }

      // Selecting everything visible never deletes hidden content.
      const h3 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h3, SPEC_HTML, SPEC_COMMENTS);
        view.setActive(['L', 'R']);
        const range = selectHostRange(document, host, 0, 5);
        check(range.toString() === `ab${GAP}cd`, 'whole projection selected');
        check(view.replace(range, 'Q') === true, 'replace all visible text');
        check(scribe.getTextContent() === 'QHIDE', 'hidden text survives a full visible selection');
        const snap = view.snapshot();
        check(snap.comments[0].from === 0 && snap.comments[0].to === 1 && snap.comments[0].status === 'attached',
          'comment L keeps the inserted text');
        check(snap.comments[1].status === 'empty', 'comment R collapses to empty');
        check(host.textContent === `Q${GAP}`, 'projection after the full visible replace');
        view.destroy();
      } finally {
        await h3.close();
      }

      // A BR counts as one newline and is deleted as a single source character.
      const h4 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h4, '<p>ab<br>cd</p>', [
          {id: 'A', body: 'a', from: 0, to: 5}
        ]);
        view.setActive(['A']);
        check(view.snapshot().visibleText === 'ab\ncd', 'BR counts as one newline');
        check(view.replace(selectHostRange(document, host, 1, 4), 'X') === true, 'replace across a BR');
        check(scribe.getContent() === '<p>aXd</p>', 'BR deleted as a single source character');
        view.destroy();
      } finally {
        await h4.close();
      }
    }
  },
  {
    name: 'history',
    async run({check, createHost}) {
      // One replace is exactly one undo step; undo restores the document, the
      // comment ranges and the selection together.
      const h = createHost();
      try {
        const {document, scribe, host, view} = makeView(h, SPEC_HTML, SPEC_COMMENTS);
        view.setActive(['L', 'R']);
        const seen = [];
        scribe.on('scribe:content-changed', function () {
          seen.push(view.snapshot().visibleText);
        });
        const depthBefore = scribe.undoManager.length;
        view.replace(selectHostRange(document, host, 1, 4), '<em>X</em>');
        check(seen[seen.length - 1] === `aX${GAP}d`, 'snapshot and host are consistent when content-changed arrives');
        check(scribe.undoManager.length === depthBefore + 1, 'one replace is exactly one undo step');
        check(scribe.getContent() === SPEC_REPLACED, 'replaced content');
        scribe.getCommand('undo').execute();
        check(seen[seen.length - 1] === `ab${GAP}cd`, 'snapshot and host are consistent on undo');
        check(scribe.getContent() === SPEC_HTML, 'undo restores the document');
        check(host.textContent === `ab${GAP}cd`, 'undo rebuilds the projection');
        let snap = view.snapshot();
        check(snap.comments[0].to === 2 && snap.comments[1].to === 8, 'undo restores the comment ranges');
        check(document.getSelection().toString() === `b${GAP}c`, 'undo restores the selection');
        scribe.getCommand('redo').execute();
        check(seen[seen.length - 1] === `aX${GAP}d`, 'snapshot and host are consistent on redo');
        check(scribe.getContent() === SPEC_REPLACED, 'redo restores the replacement');
        snap = view.snapshot();
        check(snap.comments[1].from === 6 && snap.comments[1].to === 7, 'redo restores the adjusted comments');
        check(host.textContent === `aX${GAP}d`, 'redo rebuilds the projection');
        view.destroy();
      } finally {
        await h.close();
      }

      // Rejected replaces and formatter exceptions keep the redo stack.
      const h2 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h2, SPEC_HTML, SPEC_COMMENTS);
        view.setActive(['L', 'R']);
        view.replace(selectHostRange(document, host, 1, 4), '<em>X</em>');
        scribe.getCommand('undo').execute();
        check(scribe.undoManager.position === 1, 'redo available after undo');
        const gap = host.querySelector('span[data-comment-gap]');
        const gapRange = document.createRange();
        gapRange.setStartBefore(gap);
        gapRange.setEndAfter(gap);
        check(view.replace(gapRange, 'Y') === false, 'gap-only replace rejected');
        let mode = null;
        scribe.registerHTMLFormatter('sanitize', function (html) {
          if (mode === 'blank') return '';
          if (mode === 'boom') throw new Error('formatter failed');
          return html;
        });
        mode = 'blank';
        check(view.replace(selectHostRange(document, host, 1, 4), 'Y') === false, 'blank formatter rejected');
        mode = 'boom';
        let threw = false;
        try {
          view.replace(selectHostRange(document, host, 1, 4), 'Y');
        } catch (error) {
          threw = error.message === 'formatter failed';
        }
        mode = null;
        check(threw, 'formatter exception propagates');
        check(scribe.getContent() === SPEC_HTML, 'document preserved after failures');
        check(host.textContent === `ab${GAP}cd`, 'projection preserved after failures');
        check(scribe.undoManager.position === 1 && scribe.undoManager.length === 1, 'redo stack preserved');
        scribe.getCommand('redo').execute();
        check(scribe.getContent() === SPEC_REPLACED, 'redo still works after rejected replaces');
        check(host.textContent === `aX${GAP}d`, 'projection rebuilt on redo');
        view.destroy();
      } finally {
        await h2.close();
      }

      // Undo/redo rebuilds the projection with the current active set.
      const h3 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h3, SPEC_HTML, SPEC_COMMENTS);
        view.setActive(['L', 'R']);
        view.replace(selectHostRange(document, host, 1, 4), '<em>X</em>');
        view.setActive(['R']);
        check(host.textContent === `${GAP}d`, 'only the active comment is shown');
        scribe.getCommand('undo').execute();
        check(scribe.getContent() === SPEC_HTML, 'undo restores the document');
        check(host.textContent === `${GAP}cd`, 'projection rebuilt with the current active set');
        check(view.snapshot().active.join(',') === 'R', 'active set survives undo');
        scribe.getCommand('redo').execute();
        check(host.textContent === `${GAP}d`, 'redo keeps the active set too');
        view.destroy();
      } finally {
        await h3.close();
      }

      // The formatter does not run again on redo.
      const h4 = createHost();
      try {
        const {document, scribe, host, view} = makeView(h4, SPEC_HTML, SPEC_COMMENTS);
        view.setActive(['L', 'R']);
        let formatted = 0;
        scribe.registerHTMLFormatter('sanitize', function (html) { formatted++; return html; });
        view.replace(selectHostRange(document, host, 1, 4), '<em>X</em>');
        check(formatted === 1, 'formatter ran once for the replace');
        scribe.getCommand('undo').execute();
        scribe.getCommand('redo').execute();
        check(formatted === 1, 'formatter does not re-run on redo');
        check(scribe.getContent() === SPEC_REPLACED, 'redo content');
        view.destroy();
      } finally {
        await h4.close();
      }
    }
  }
];

export {cases};
