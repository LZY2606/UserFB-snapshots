/*************************************************************
 * tests/branch-range.mjs
 *
 * Exercises the opt-in `branchRangeEditing` structure-preserving
 * branch range feature against the real MathField production code:
 * same-block ranges, cross-branch fraction ranges, nested fractions,
 * whole-command deletion, reverse direction, continued input after
 * editing, real mouse drag selection with highlight assertions,
 * validation, and teardown/release semantics.
 *
 * Runs under both task_support/run.mjs (real Chrome) and
 * task_support/baseline.mjs (happy-dom model host).
 *************************************************************/

function createField(check, options, latex) {
  const element = document.createElement('span');
  document.getElementById('fixture').appendChild(element);
  const MQ = window.MathQuill.getInterface(3);
  const api = MQ.MathField(element, Object.assign({ branchRangeEditing: true }, options || {}));
  if (latex !== undefined) api.latex(latex);
  return { api, element, controller: api.__controller, root: api.__controller.root };
}

function childrenOf(block) {
  const out = [];
  block.eachChild((node) => {
    out.push(node);
    return undefined;
  });
  return out;
}

function findFraction(root) {
  let frac = root.getEnd(-1);
  while (frac && frac.ctrlSeq !== '\\frac') frac = frac[1];
  return frac;
}

function nodeElement(node) {
  return node.domFrag().oneElement();
}

function highlightedNodes(element) {
  return [...element.querySelectorAll('.mq-branch-selected')]
    .map((el) => el.mqCmdNode || el.mqBlockNode || null);
}

function specKey(spec) {
  return JSON.stringify(spec);
}

/**
 * In layout-less hosts (happy-dom) getBoundingClientRect returns zeros;
 * install a tiny deterministic geometry so coordinate-based `seek` can
 * place gaps. Real browsers keep their own layout and skip the shim.
 */
function installGeometryShimIfNeeded() {
  const probe = document.createElement('var');
  probe.textContent = 'x';
  document.body.appendChild(probe);
  // Real browsers (Chrome in run.mjs) give text elements non-zero rects;
  // the layout-less happy-dom host returns all-zero rects and needs the shim.
  const needsShim = probe.getBoundingClientRect().width === 0;
  probe.remove();
  if (!needsShim) return false;

  const proto = window.Element.prototype;
  proto.getClientRects = function () {
    return [{}];
  };
  proto.getBoundingClientRect = function () {
    return {
      top: 0, left: 0, right: 20, bottom: 20,
      width: 20, height: 20, x: 0, y: 0,
      toJSON() { return {}; },
    };
  };
  try {
    Object.defineProperty(window.HTMLElement.prototype, 'offsetWidth', {
      configurable: true,
      get() { return 20; },
    });
  } catch (e) { /* happy-dom may already define it */ }
  return true;
}

function fireMouseEvent(type, target, clientX, clientY) {
  const event = new window.MouseEvent(type, {
    bubbles: true,
    cancelable: true,
    composed: true,
    view: window,
    button: 0,
    clientX,
    clientY,
  });
  target.dispatchEvent(event);
  return event;
}

function rightEdgeCoordinates(el) {
  const rect = el.getBoundingClientRect();
  return {
    x: Math.max(rect.left + 1, rect.right - Math.min(3, Math.max(1, rect.width / 4))),
    y: rect.top + Math.max(1, rect.height / 2),
  };
}

export async function run(check) {
  const shimmed = installGeometryShimIfNeeded();

  // ------------------------------------------------------------------
  // 1. API surface and initial state
  // ------------------------------------------------------------------
  {
    const { api } = createField(check);
    check(typeof api.selectBranchRange === 'function', 'enabled MathField exposes selectBranchRange');
    check(typeof api.branchRange === 'function', 'enabled MathField exposes branchRange');
    check(api.branchRange() === null, 'branchRange() is null before selection');
  }

  // A field without the opt-in keeps the classic surface/behavior.
  {
    const element = document.createElement('span');
    document.getElementById('fixture').appendChild(element);
    const classic = window.MathQuill.getInterface(3).MathField(element);
    check(typeof classic.selectBranchRange === 'undefined', 'default field keeps classic API surface');
    classic.latex('x+\\frac{ab}{cd}+y');
    const cursor = classic.__controller.cursor;
    const frac = findFraction(classic.__controller.root);
    check(!!frac, 'classic field parses fraction');
    cursor.insAtRightEnd(frac.getEnd(-1));
    cursor.startSelection();
    cursor.insAtLeftEnd(frac.getEnd(1));
    cursor.select();
    check(
      cursor.selection.getEnd(-1) === frac && cursor.selection.getEnd(1) === frac,
      'classic cross-block drag still promotes to whole fraction'
    );
    classic.typedText('z');
    check(classic.latex() === 'x+z+y', 'classic selection replacement still removes whole fraction');
  }

  // ------------------------------------------------------------------
  // 2. Same-block contiguous range deletes consecutive nodes
  // ------------------------------------------------------------------
  {
    const { api, element } = createField(check, null, 'x+abc+y');
    // root children: x(0) +(1) a(2) b(3) c(4) +(5) y(6)
    api.selectBranchRange({ path: [], offset: 3 }, { path: [], offset: 5 }); // after a .. after c
    const spec = api.branchRange();
    check(!!spec, 'same-block range active');
    const hl = highlightedNodes(element);
    check(hl.length === 2 && hl[0] && hl[1] && hl[0].ctrlSeq === 'b' && hl[1].ctrlSeq === 'c',
      'same-block highlight covers b,c (got ' + hl.map((n) => n && n.ctrlSeq).join(',') + ')');
    api.keystroke('Backspace');
    check(api.latex() === 'x+a+y', 'same-block delete removes contiguous b,c: ' + api.latex());
    check(api.branchRange() === null, 'range cleared after same-block delete');
    api.typedText('z');
    check(api.latex() === 'x+az+y', 'same-block typing lands at anchor gap after a: ' + api.latex());
    api.keystroke('Left');
    api.typedText('q');
    check(api.latex() === 'x+aqz+y', 'left movement then typing works after edit: ' + api.latex());
  }

  // ------------------------------------------------------------------
  // 3. Canonical cross-branch fraction range (forward)
  //    x+\frac{ab}{cd}+y : num path [[2,0]], den path [[2,1]]
  //    anchor = numerator gap after a (offset 1)
  //    head   = denominator gap after c (offset 1)
  // ------------------------------------------------------------------
  {
    const { api, element, root } = createField(check, null, 'x+\\frac{ab}{cd}+y');
    const frac = findFraction(root);
    const numerator = frac.getEnd(-1);
    const denominator = frac.getEnd(1);
    check(numerator.latex() === 'ab' && denominator.latex() === 'cd', 'fixture fraction branches');

    const anchor = { path: [[2, 0]], offset: 1 };
    const head = { path: [[2, 1]], offset: 1 };
    api.selectBranchRange(anchor, head);
    const spec = api.branchRange();
    check(!!spec, 'cross-branch range active');
    check(specKey(spec.anchor) === specKey(anchor), 'branchRange preserves anchor descriptor/direction');
    check(specKey(spec.head) === specKey(head), 'branchRange preserves head descriptor/direction');

    const selectedEls = [...element.querySelectorAll('.mq-branch-selected')];
    check(selectedEls.length === 2, 'exactly two actual nodes highlighted, got ' + selectedEls.length);
    const selectedTexts = selectedEls.map((el) => (el.textContent || '').trim()).sort();
    check(JSON.stringify(selectedTexts) === JSON.stringify(['b', 'c']),
      'highlight follows numerator tail b and denominator head c: ' + JSON.stringify(selectedTexts));

    const numB = childrenOf(numerator)[1];
    const denC = childrenOf(denominator)[0];
    check(selectedEls[0].mqCmdNode === numB || selectedEls[1].mqCmdNode === numB, 'highlighted node is the real numerator b');
    check(selectedEls.some((el) => el.mqCmdNode === denC), 'highlighted node is the real denominator c');
    check(!nodeElement(frac).classList.contains('mq-branch-selected'), 'fraction shell/line not highlighted');
    check(!nodeElement(numerator).classList.contains('mq-branch-selected'), 'numerator block itself not highlighted');
    check(!nodeElement(denominator).classList.contains('mq-branch-selected'), 'denominator block itself not highlighted');
    check(!nodeElement(childrenOf(numerator)[0]).classList.contains('mq-branch-selected'), 'untraversed numerator a not highlighted');
    check(!nodeElement(childrenOf(denominator)[1]).classList.contains('mq-branch-selected'), 'untraversed denominator d not highlighted');

    // Backspace path
    api.keystroke('Backspace');
    check(api.latex() === 'x+\\frac{a}{d}+y', 'forward cross-branch Backspace keeps fraction shell: ' + api.latex());
    check(api.branchRange() === null, 'branchRange null after Backspace');
    check(element.querySelectorAll('.mq-branch-selected').length === 0, 'highlight classes removed after delete');

    api.typedText('z');
    check(api.latex() === 'x+\\frac{az}{d}+y', 'typedText lands in original numerator anchor gap: ' + api.latex());

    // Arrow movement from the post-edit cursor must keep working.
    api.keystroke('Left');
    api.keystroke('Right');
    api.typedText('m');
    check(api.latex() === 'x+\\frac{azm}{d}+y' || api.latex() === 'x+\\frac{amz}{d}+y',
      'arrow movement + typing after cross-branch edit works: ' + api.latex());
  }

  // ------------------------------------------------------------------
  // 4. Reverse endpoints delete identical content but keep direction
  // ------------------------------------------------------------------
  {
    const { api, element } = createField(check, null, 'x+\\frac{ab}{cd}+y');
    const reverseAnchor = { path: [[2, 1]], offset: 1 }; // denominator after c (drag start)
    const reverseHead = { path: [[2, 0]], offset: 1 };   // numerator after a
    api.selectBranchRange(reverseAnchor, reverseHead);
    const spec = api.branchRange();
    check(specKey(spec.anchor) === specKey(reverseAnchor), 'reverse range keeps denominator as anchor');
    check(specKey(spec.head) === specKey(reverseHead), 'reverse range keeps numerator as head');
    const texts = [...element.querySelectorAll('.mq-branch-selected')]
      .map((el) => (el.textContent || '').trim()).sort();
    check(JSON.stringify(texts) === JSON.stringify(['b', 'c']), 'reverse highlights same traversed nodes');

    // Del (forward delete key) is wired to the same branch deletion.
    api.keystroke('Del');
    check(api.latex() === 'x+\\frac{a}{d}+y', 'reverse + Del deletes same content: ' + api.latex());
    api.typedText('z');
    check(api.latex() === 'x+\\frac{a}{zd}+y', 'reverse edit continues at reverse anchor gap: ' + api.latex());
    api.keystroke('Right');
    api.typedText('k');
    check(api.latex() === 'x+\\frac{a}{zdk}+y', 'reverse field stays editable after arrow movement: ' + api.latex());
  }

  // ------------------------------------------------------------------
  // 5. Same-gap empty range: no selection read, no deletion
  // ------------------------------------------------------------------
  {
    const { api, element } = createField(check, null, 'x+\\frac{ab}{cd}+y');
    const gap = { path: [[2, 0]], offset: 1 };
    api.selectBranchRange(gap, gap);
    check(api.branchRange() === null, 'identical endpoints produce no active range');
    check(api.latex() === 'x+\\frac{ab}{cd}+y', 'empty range does not delete');
    check(element.querySelectorAll('.mq-branch-selected').length === 0, 'empty range has no highlight');
  }

  // ------------------------------------------------------------------
  // 6. Invalid descriptors throw before mutating the selection
  // ------------------------------------------------------------------
  {
    const { api } = createField(check, null, 'x+\\frac{ab}{cd}+y');
    const goodAnchor = { path: [[2, 0]], offset: 1 };
    const goodHead = { path: [[2, 1]], offset: 1 };
    api.selectBranchRange(goodAnchor, goodHead);

    const badCalls = [
      [{ path: [[9, 0]], offset: 0 }, { path: [], offset: 0 }],       // command index OOB
      [{ path: [[2, 9]], offset: 0 }, { path: [], offset: 0 }],       // child-block index OOB
      [{ path: [], offset: 99 }, { path: [], offset: 0 }],            // offset OOB
      [{ path: [[0]], offset: 0 }, { path: [], offset: 0 }],          // malformed step
      [{ path: [['x', 0]], offset: 0 }, { path: [], offset: 0 }],      // non-integer step
      [null, { path: [], offset: 0 }],                                // missing endpoint
    ];
    for (const [a, h] of badCalls) {
      let threw = false;
      try { api.selectBranchRange(a, h); } catch (e) { threw = true; }
      check(threw, 'invalid branch endpoint throws for ' + JSON.stringify(a));
      check(specKey(api.branchRange().anchor) === specKey(goodAnchor), 'previous range survives invalid call');
    }
    check(api.latex() === 'x+\\frac{ab}{cd}+y', 'tree unchanged after invalid selection calls');
  }

  // ------------------------------------------------------------------
  // 7. Range covering all sub-block boundaries removes the whole command
  //    Anchor inside the doomed command -> cursor remaps to the nearest
  //    surviving parent gap; typing/arrows keep working.
  // ------------------------------------------------------------------
  {
    const { api } = createField(check, null, 'x+\\frac{ab}{cd}+y');
    // numerator left gap .. denominator right gap covers every frac block
    api.selectBranchRange({ path: [[2, 0]], offset: 0 }, { path: [[2, 1]], offset: 2 });
    api.keystroke('Backspace');
    check(api.latex() === 'x++y', 'all-block coverage deletes entire fraction: ' + api.latex());
    check(api.branchRange() === null, 'range gone after full-command delete');
    api.typedText('z');
    check(api.latex() === 'x+z+y', 'cursor remapped to parent gap at former fraction slot: ' + api.latex());
    api.keystroke('Left');
    api.keystroke('Right');
    api.typedText('w');
    check(api.latex() === 'x+zw+y', 'typing after arrow movement post full-delete works: ' + api.latex());
  }

  // Outer parent gaps around a command select the command itself.
  {
    const { api, element } = createField(check, null, 'x+\\sqrt{ab}+y');
    // root children x(0) +(1) \sqrt(2) +(3) y(4)
    api.selectBranchRange({ path: [], offset: 2 }, { path: [], offset: 3 });
    const hl = element.querySelectorAll('.mq-branch-selected');
    check(hl.length >= 1, 'whole sqrt command highlighted (' + hl.length + ' nodes)');
    const sqrtEl = (() => {
      let n = api.__controller.root.getEnd(-1);
      while (n && n.ctrlSeq !== '\\sqrt') n = n[1];
      return n;
    })();
    check(!!sqrtEl && nodeElement(sqrtEl).classList.contains('mq-branch-selected'), 'sqrt command element itself highlighted');
    api.keystroke('Del');
    check(api.latex() === 'x++y', 'outer-gap range deletes whole radical: ' + api.latex());
    api.typedText('r');
    check(api.latex() === 'x+r+y', 'input after radical deletion lands in parent gap: ' + api.latex());
  }

  // ------------------------------------------------------------------
  // 8. Nested fractions and empty surviving blocks remain usable
  //    \frac{\frac{ab}{cd}}{ef}
  //    anchor: inner numerator after a  -> path [[0,0],[0,0]] off 1
  //    head:   outer denominator after e -> path [[0,1]] off 1
  //    traversed: inner num tail b, inner den c,d, outer den head e
  // ------------------------------------------------------------------
  {
    const { api, element, root } = createField(check, null, '\\frac{\\frac{ab}{cd}}{ef}');
    const outer = findFraction(root);
    const outerNum = outer.getEnd(-1);       // contains inner frac
    const outerDen = outer.getEnd(1);        // e f
    const inner = childrenOf(outerNum)[0];
    check(inner && inner.ctrlSeq === '\\frac', 'nested fraction found in outer numerator');
    const innerNum = inner.getEnd(-1);
    const innerDen = inner.getEnd(1);

    api.selectBranchRange(
      { path: [[0, 0], [0, 0]], offset: 1 },
      { path: [[0, 1]], offset: 1 }
    );
    const texts = [...element.querySelectorAll('.mq-branch-selected')]
      .map((el) => (el.textContent || '').trim()).sort();
    check(JSON.stringify(texts) === JSON.stringify(['b', 'c', 'd', 'e']),
      'nested cross-branch highlight covers b,c,d,e: ' + JSON.stringify(texts));

    api.keystroke('Backspace');
    const latexAfter = api.latex();
    check(latexAfter.indexOf('\\frac{a}') >= 0, 'inner numerator shell keeps a: ' + latexAfter);
    check(latexAfter.indexOf('{f}') >= 0, 'outer denominator shell keeps f: ' + latexAfter);
    check(latexAfter.indexOf('\\frac{') === 2 || latexAfter.startsWith('\\frac{'), 'outer fraction shell retained: ' + latexAfter);

    // Anchor lands in the surviving inner numerator gap after a.
    api.typedText('z');
    check(api.latex().indexOf('\\frac{az}') >= 0, 'nested anchor typing lands in inner numerator: ' + api.latex());

    // The emptied inner denominator is still a live typeable block.
    check(innerDen.isEmpty(), 'inner denominator was emptied by partial traversal');
    const cursor = api.__controller.cursor;
    cursor.insAtRightEnd(innerDen);
    api.typedText('q');
    check(innerDen.latex() === 'q', 'necessary empty branch block still accepts input: ' + api.latex());
  }

  // ------------------------------------------------------------------
  // 9. write() replaces a branch range (LaTeX insertion path)
  // ------------------------------------------------------------------
  {
    const { api } = createField(check, null, 'x+\\frac{ab}{cd}+y');
    api.selectBranchRange({ path: [[2, 0]], offset: 1 }, { path: [[2, 1]], offset: 1 });
    api.write('T');
    // Branch deletion leaves frac{a}{d} with the cursor at the numerator
    // anchor gap (after surviving a); write inserts the parsed latex there.
    check(api.latex() === 'x+\\frac{aT}{d}+y', 'write() consumes branch range and inserts at anchor: ' + api.latex());
    check(api.branchRange() === null, 'branch range cleared by write');
  }

  // ------------------------------------------------------------------
  // 10. Real mouse drag across the fraction branches
  // ------------------------------------------------------------------
  {
    const { api, element, root } = createField(check, null, 'x+\\frac{ab}{cd}+y');
    const frac = findFraction(root);
    const numerator = frac.getEnd(-1);
    const denominator = frac.getEnd(1);
    const aNode = childrenOf(numerator)[0];
    const cNode = childrenOf(denominator)[0];
    const aEl = nodeElement(aNode);
    const cEl = nodeElement(cNode);

    const aPos = shimmed ? { x: 19, y: 10 } : rightEdgeCoordinates(aEl);
    const cPos = shimmed ? { x: 19, y: 10 } : rightEdgeCoordinates(cEl);

    fireMouseEvent('mousedown', aEl, aPos.x, aPos.y);
    check(api.__controller.branchDragAnchor &&
      specKey(api.__controller.branchDragAnchor) === specKey({ path: [[2, 0]], offset: 1 }),
      'mousedown gap encoded as numerator after-a anchor: ' +
        JSON.stringify(api.__controller.branchDragAnchor));

    // A mousemove targeting c (the root-level mousemove listener records
    // the target; the document listener performs the branch seek).
    fireMouseEvent('mousemove', cEl, cPos.x, cPos.y);
    const spec = api.branchRange();
    check(!!spec, 'mouse drag created a branch range');
    check(spec && specKey(spec.anchor) === specKey({ path: [[2, 0]], offset: 1 }),
      'mouse anchor is the mousedown numerator gap');
    check(spec && specKey(spec.head) === specKey({ path: [[2, 1]], offset: 1 }),
      'mouse head is the moved-to denominator after-c gap');

    const texts = [...element.querySelectorAll('.mq-branch-selected')]
      .map((el) => (el.textContent || '').trim()).sort();
    check(JSON.stringify(texts) === JSON.stringify(['b', 'c']),
      'real mouse drag highlights exactly b and c: ' + JSON.stringify(texts));

    fireMouseEvent('mouseup', cEl, cPos.x, cPos.y);
    check(!!api.branchRange(), 'range retained after mouseup');
    check(api.__controller.branchDragAnchor === null, 'drag anchor cleared on mouseup');

    api.keystroke('Backspace');
    check(api.latex() === 'x+\\frac{a}{d}+y', 'mouse-selected range deletes through Backspace: ' + api.latex());
    api.typedText('z');
    check(api.latex() === 'x+\\frac{az}{d}+y', 'mouse selection supports continued replacement typing: ' + api.latex());
  }

  // Reverse mouse drag (denominator -> numerator) as well.
  {
    const { api, root } = createField(check, null, 'x+\\frac{ab}{cd}+y');
    const frac = findFraction(root);
    const numerator = frac.getEnd(-1);
    const denominator = frac.getEnd(1);
    const cEl = nodeElement(childrenOf(denominator)[0]);
    const aEl = nodeElement(childrenOf(numerator)[0]);
    const cPos = shimmed ? { x: 19, y: 10 } : rightEdgeCoordinates(cEl);
    const aPos = shimmed ? { x: 19, y: 10 } : rightEdgeCoordinates(aEl);

    fireMouseEvent('mousedown', cEl, cPos.x, cPos.y);
    fireMouseEvent('mousemove', aEl, aPos.x, aPos.y);
    const spec = api.branchRange();
    check(spec && specKey(spec.anchor) === specKey({ path: [[2, 1]], offset: 1 }),
      'reverse mouse drag anchor stays denominator');
    check(spec && specKey(spec.head) === specKey({ path: [[2, 0]], offset: 1 }),
      'reverse mouse drag head is numerator');
    fireMouseEvent('mouseup', aEl, aPos.x, aPos.y);
    api.keystroke('Del');
    check(api.latex() === 'x+\\frac{a}{d}+y', 'reverse mouse drag deletes identically: ' + api.latex());
  }

  // ------------------------------------------------------------------
  // 11. Teardown: latex reset / empty / revert release old ranges and
  //     do not keep references to detached nodes.
  // ------------------------------------------------------------------
  {
    const { api, element } = createField(check, null, 'x+\\frac{ab}{cd}+y');
    api.selectBranchRange({ path: [[2, 0]], offset: 1 }, { path: [[2, 1]], offset: 1 });
    const oldHighlight = element.querySelector('.mq-branch-selected');
    check(!!oldHighlight, 'highlight present before reset');
    api.latex('1+1');
    check(api.branchRange() === null, 'latex() reset releases branch range');
    check(element.querySelectorAll('.mq-branch-selected').length === 0, 'highlight DOM cleared by reset');
    check(oldHighlight.isConnected === false, 'old highlighted node is detached after reset');

    api.latex('x+\\frac{ab}{cd}+y');
    api.selectBranchRange({ path: [[2, 0]], offset: 1 }, { path: [[2, 1]], offset: 1 });
    api.empty();
    check(api.branchRange() === null, 'empty() releases branch range');
    check(api.latex() === '', 'empty field latex is empty');

    api.latex('x+\\frac{ab}{cd}+y');
    api.selectBranchRange({ path: [[2, 0]], offset: 1 }, { path: [[2, 1]], offset: 1 });
    api.revert();
    check(!element.querySelector('.mq-root-block'), 'revert() removes field root DOM');
    check(element.querySelectorAll('.mq-branch-selected').length === 0, 'revert drops branch highlight DOM');
  }

  // ------------------------------------------------------------------
  // 12. Superscript/subscript internal block ordering participates.
  //     x_{ab}^{cd} (welded SupSub: sub block then sup block)
  //     select sub tail b -> sup head c across the internal blocks.
  // ------------------------------------------------------------------
  {
    const { api, element, root } = createField(check, null, 'x_{ab}^{cd}');
    // root children: x(0), welded SupSub(1) with linked blocks [sub, sup]
    let supsub = root.getEnd(-1);
    while (supsub && supsub.ctrlSeq !== '_' && supsub.ctrlSeq !== '_{...}^{...}') supsub = supsub[1];
    check(!!supsub && !!supsub.sub && !!supsub.sup, 'welded SupSub has sub and sup blocks');
    const subBlock = supsub.sub || childrenOf(supsub)[0];
    const supBlock = supsub.sup || childrenOf(supsub)[1];
    check(subBlock && subBlock.latex() === 'ab', 'sub block ab: ' + (subBlock && subBlock.latex()));
    check(supBlock && supBlock.latex() === 'cd', 'sup block cd: ' + (supBlock && supBlock.latex()));
    // path: root command index 1 (SupSub), child-block index 0 = sub; then offset 1 after a.
    // head: same command block index 1 = sup; offset 1 after c.
    api.selectBranchRange({ path: [[1, 0]], offset: 1 }, { path: [[1, 1]], offset: 1 });
    const texts = [...element.querySelectorAll('.mq-branch-selected')]
      .map((el) => (el.textContent || '').trim()).sort();
    check(JSON.stringify(texts) === JSON.stringify(['b', 'c']),
      'sup/sub branch order highlights sub tail b and sup head c: ' + JSON.stringify(texts));
    api.keystroke('Backspace');
    const after = api.latex();
    check(after.indexOf('a') >= 0 && after.indexOf('d') >= 0, 'sup/sub shell and untouched chars survive: ' + after);
    check(/_\{a\}/.test(after) || after.indexOf('{a}') >= 0, 'sub block keeps a: ' + after);
    check(/\^\{d\}/.test(after) || after.indexOf('{d}') >= 0, 'sup block keeps d: ' + after);
    api.typedText('z');
    check(api.latex().indexOf('az') >= 0, 'typing lands at sub anchor after a: ' + api.latex());
  }
}
