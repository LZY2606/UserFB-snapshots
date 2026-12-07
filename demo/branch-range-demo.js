/* Demo wiring for the MathQuill branch-range feature.
 * The production bundle (mathquill-branch-range.js) exposes window.MathQuill.
 */
(function () {
  'use strict';

  var MQ = window.MathQuill.getInterface(3);

  function $(id) { return document.getElementById(id); }

  function makeField(el, onEdit) {
    return MQ.MathField(el, {
      branchRangeEditing: true,
      handlers: {
        edit: function () { if (onEdit) onEdit(); },
      },
    });
  }

  function refreshReadout(api, latexEl, rangeEl) {
    if (!api || !latexEl || !rangeEl) return;
    latexEl.textContent = api.latex();
    var range = typeof api.branchRange === 'function' ? api.branchRange() : null;
    rangeEl.textContent = range ? JSON.stringify(range, null, 2) : 'null';
  }

  function bindScenario(cfg) {
    var api;
    function refresh() {
      refreshReadout(api, $(cfg.latexOutId), $(cfg.rangeOutId));
    }
    // The edit handler can fire during construction (initial latex),
    // before `api` is assigned; refresh() guards on that.
    api = makeField($(cfg.fieldId), refresh);
    api.latex(cfg.latex);

    cfg.buttons.forEach(function (b) {
      var btn = $(b.id);
      if (!btn) return;
      btn.addEventListener('click', function () {
        if (b.reset) api.latex(cfg.latex);
        if (b.action) b.action(api, cfg);
        refresh();
        if (b.focus !== false) api.focus();
      });
    });

    refresh();
    // Keep the readout in sync while the user drags with the mouse.
    setInterval(refresh, 150);
    return api;
  }

  // ------------------------------------------------------------------
  // Main scenario: x + (ab/cd) + y — drag from numerator middle to
  // denominator middle, only b (numerator tail) and c (denominator
  // head) are highlighted.
  // ------------------------------------------------------------------
  bindScenario({
    fieldId: 'main-field',
    latexOutId: 'main-latex',
    rangeOutId: 'main-range',
    latex: 'x+\\frac{ab}{cd}+y',
    buttons: [
      {
        id: 'btn-select-forward',
        label: '正向跨分支选取',
        reset: true,
        action: function (api) {
          api.selectBranchRange(
            { path: [[2, 0]], offset: 1 }, // 分子 a 后
            { path: [[2, 1]], offset: 1 }  // 分母 c 后
          );
        },
      },
      {
        id: 'btn-select-reverse',
        label: '反向跨分支选取',
        reset: true,
        action: function (api) {
          api.selectBranchRange(
            { path: [[2, 1]], offset: 1 }, // anchor: 分母 c 后
            { path: [[2, 0]], offset: 1 }  // head: 分子 a 后
          );
        },
      },
      {
        id: 'btn-backspace',
        label: 'Backspace 删除',
        action: function (api) { api.keystroke('Backspace'); },
      },
      {
        id: 'btn-del',
        label: 'Del 删除',
        action: function (api) { api.keystroke('Del'); },
      },
      {
        id: 'btn-type-z',
        label: '输入 z 替换',
        action: function (api) { api.typedText('z'); },
      },
      {
        id: 'btn-write',
        label: "write('T')",
        action: function (api) { api.write('T'); },
      },
      {
        id: 'btn-clear-range',
        label: '取消选区',
        action: function (api) { api.clearSelection(); },
      },
      {
        id: 'btn-reset',
        label: '重置公式',
        reset: true,
        action: function () {},
      },
      {
        id: 'btn-empty',
        label: '清空字段',
        action: function (api) { api.empty(); },
      },
    ],
  });

  // ------------------------------------------------------------------
  // Nested scenario: \frac{\frac{ab}{cd}}{ef}
  // Anchor inside the inner numerator after a; head in the outer
  // denominator after e. Traversed nodes: b, c, d, e.
  // Path: root[0] = outer frac; block 0 = outer numerator (contains
  // inner frac at command index 0); [0,0] = inner numerator.
  // Head: outer frac block 1 = outer denominator.
  // ------------------------------------------------------------------
  bindScenario({
    fieldId: 'nested-field',
    latexOutId: 'nested-latex',
    rangeOutId: 'nested-range',
    latex: '\\frac{\\frac{ab}{cd}}{ef}',
    buttons: [
      {
        id: 'btn-nested-select',
        label: '嵌套跨分支选取',
        reset: true,
        action: function (api) {
          api.selectBranchRange(
            { path: [[0, 0], [0, 0]], offset: 1 },
            { path: [[0, 1]], offset: 1 }
          );
        },
      },
      {
        id: 'btn-nested-delete',
        label: '删除并保留分式壳',
        action: function (api) { api.keystroke('Backspace'); },
      },
      {
        id: 'btn-nested-type',
        label: '在分子间隙输入 z',
        action: function (api) { api.typedText('z'); },
      },
      {
        id: 'btn-nested-reset',
        label: '重置嵌套公式',
        reset: true,
        action: function () {},
      },
    ],
  });

  // ------------------------------------------------------------------
  // Sup/sub scenario: x_{ab}^{cd} — internal child block order is
  // sub first, then sup (the welded SupSub keeps both blocks).
  // ------------------------------------------------------------------
  bindScenario({
    fieldId: 'supsub-field',
    latexOutId: 'supsub-latex',
    rangeOutId: 'supsub-range',
    latex: 'x_{ab}^{cd}',
    buttons: [
      {
        id: 'btn-supsub-select',
        label: '上下标跨块选取',
        reset: true,
        action: function (api) {
          api.selectBranchRange(
            { path: [[1, 0]], offset: 1 }, // 下标块 a 后
            { path: [[1, 1]], offset: 1 }  // 上标块 c 后
          );
        },
      },
      {
        id: 'btn-supsub-delete',
        label: 'Backspace 删除',
        action: function (api) { api.keystroke('Backspace'); },
      },
      {
        id: 'btn-supsub-reset',
        label: '重置',
        reset: true,
        action: function () {},
      },
    ],
  });
})();
