// Browser example for the Blockly `variables_let` block-scoped local variable
// feature.
//
// Build the ESM sources first:
//   node task_support/build-browser.cjs
// Then serve the repository root with any static server, e.g.
//   python3 -m http.server 8080
// and open http://localhost:8080/task_support/browser-example/index.html
//
// This file is native ESM and imports the emitted modules under .task-build.

import * as Blockly from '../../.task-build/core/blockly.js';
// Register the standard variable blocks (including variables_let) and math
// blocks (math_number / math_change).
import '../../.task-build/blocks/variables.js';
import '../../.task-build/blocks/math.js';
import enLocale from '../../.task-build/en.js';
import {javascriptGenerator} from '../../.task-build/generators/javascript.js';

Blockly.setLocale(enLocale);

const mediaUrl = new URL('../../media/', import.meta.url).href;

const toolbox = {
  kind: 'categoryToolbox',
  contents: [
    {
      kind: 'category',
      name: '局部变量 variables_let',
      colour: 330,
      contents: [
        {kind: 'block', type: 'variables_let'},
        {kind: 'block', type: 'variables_get'},
        {kind: 'block', type: 'variables_set'},
        {kind: 'block', type: 'math_change'},
      ],
    },
    {
      kind: 'category',
      name: '数学',
      colour: 230,
      contents: [{kind: 'block', type: 'math_number'}],
    },
  ],
};

const workspace = Blockly.inject('blockly-div', {
  toolbox,
  media: mediaUrl,
  sounds: false,
  grid: {spacing: 20, length: 1, colour: '#e5e7eb', snap: true},
  zoom: {controls: true, wheel: true, startScale: 0.9},
  trashcan: true,
});

const codeEl = document.getElementById('code');
const resultEl = document.getElementById('result');

function setResult(text, kind) {
  resultEl.textContent = text;
  resultEl.className = kind || '';
}

const numberBlock = (value) => ({
  kind: 'block',
  type: 'math_number',
  fields: {NUM: value},
});

const varField = (id) => ({id});

/**
 * Nested same-name demonstration. JSON edges are explicit: `inputs.DO.block`
 * is the first statement in the DO slot and its `next` chains the rest of the
 * DO stack; a block's own `next` is the chain outside its scope.
 *
 *   global x = 3
 *   let x = 1                 (outer local, id l1-x)
 *     let x = 2               (inner local, id l2-x)
 *       change x by 1         -> inner x becomes 3
 *       pInner = get x (inner)
 *     pOuter = get x (outer)  (chain after inner, still inside outer DO)
 *   pGlobal = get x (global)  (outer NEXT edge, outside every local)
 */
function buildNestedDemoState() {
  // Chain after the inner declaration, still inside the outer DO slot.
  const outerGet = {
    type: 'variables_get',
    id: 'get-outer-x',
    fields: {VAR: varField('l1-x')},
  };
  const setOuter = {
    type: 'variables_set',
    id: 'set-p-outer',
    fields: {VAR: varField('g-po')},
    inputs: {VALUE: {block: outerGet}},
  };

  // Inner DO chain: change inner x by 1, then set pInner to inner x.
  const innerGet = {
    type: 'variables_get',
    id: 'get-inner-x',
    fields: {VAR: varField('l2-x')},
  };
  const setInner = {
    type: 'variables_set',
    id: 'set-p-inner',
    fields: {VAR: varField('g-pi')},
    inputs: {VALUE: {block: innerGet}},
  };
  const changeInner = {
    type: 'math_change',
    id: 'change-inner-x',
    fields: {VAR: varField('l2-x')},
    inputs: {DELTA: {block: numberBlock(1)}},
    next: {block: setInner},
  };
  const innerLet = {
    type: 'variables_let',
    id: 'let-inner',
    fields: {VAR: 'x'},
    extraState: {variableId: 'l2-x'},
    inputs: {VALUE: {block: numberBlock(2)}, DO: {block: changeInner}},
    next: {block: setOuter},
  };

  const outerLet = {
    type: 'variables_let',
    id: 'let-outer',
    x: 220,
    y: 120,
    fields: {VAR: 'x'},
    extraState: {variableId: 'l1-x'},
    inputs: {
      VALUE: {block: numberBlock(1)},
      DO: {block: innerLet},
    },
    next: {
      block: {
        type: 'variables_set',
        id: 'set-p-global',
        fields: {VAR: varField('g-pg')},
        inputs: {
          VALUE: {
            block: {
              type: 'variables_get',
              id: 'get-global-x',
              fields: {VAR: varField('g-x')},
            },
          },
        },
      },
    },
  };
  const setGlobalX = {
    type: 'variables_set',
    id: 'set-global-x',
    x: 30,
    y: 30,
    fields: {VAR: varField('g-x')},
    inputs: {VALUE: {block: numberBlock(3)}},
    next: {block: outerLet},
  };
  return {
    languageVersion: 0,
    variables: [
      {name: 'x', id: 'g-x'},
      {name: 'pInner', id: 'g-pi'},
      {name: 'pOuter', id: 'g-po'},
      {name: 'pGlobal', id: 'g-pg'},
      {name: 'x', id: 'l1-x', scopeId: 'let-outer'},
      {name: 'x', id: 'l2-x', scopeId: 'let-inner'},
    ],
    blocks: {languageVersion: 0, blocks: [setGlobalX]},
  };
}

function buildDanglingDemoState() {
  return {
    languageVersion: 0,
    variables: [{name: 'x', id: 'orphan-x', scopeId: 'orphan-let'}],
    blocks: {
      languageVersion: 0,
      blocks: [
        {
          type: 'variables_let',
          id: 'orphan-let',
          x: 60,
          y: 60,
          fields: {VAR: 'x'},
          extraState: {variableId: 'orphan-x'},
          inputs: {VALUE: {block: numberBlock(0)}},
        },
        {
          type: 'variables_set',
          id: 'ref-dangling',
          x: 60,
          y: 260,
          fields: {VAR: varField('orphan-x')},
          inputs: {VALUE: {block: numberBlock(1)}},
        },
      ],
    },
  };
}

function loadState(state) {
  Blockly.serialization.workspaces.load(state, workspace);
  // Give the async event/warning pipeline a tick to update warning icons.
  setTimeout(() => {
    const errors = Blockly.Variables.getScopeErrors(workspace);
    setResult(
      errors.length
        ? `当前有 ${errors.length} 个不可用局部引用：` +
            errors.map((e) => `block=${e.blockId} variable=${e.variableId}`).join('；')
        : '结构有效：所有局部引用都在其声明的 DO 作用域内。',
      errors.length ? 'err' : 'ok',
    );
  }, 80);
}

document.getElementById('btn-demo').addEventListener('click', () => {
  codeEl.textContent = '// 已载入嵌套同名示例，点击“生成并运行 JavaScript”';
  loadState(buildNestedDemoState());
});

document.getElementById('btn-dangling').addEventListener('click', () => {
  codeEl.textContent = '// 已载入悬空引用示例：警告图标应出现在下方 set 块上';
  loadState(buildDanglingDemoState());
});

document.getElementById('btn-clear').addEventListener('click', () => {
  workspace.clear();
  codeEl.textContent = '// 工作区已清空';
  setResult('', '');
});

document.getElementById('btn-code').addEventListener('click', () => {
  let code;
  try {
    code = javascriptGenerator.workspaceToCode(workspace);
  } catch (error) {
    codeEl.textContent = '// 生成失败：' + error.message;
    setResult(
      `抛出 ${error.code || 'Error'}\nblockId=${error.blockId || '-'} variableId=${error.variableId || '-'}`,
      'err',
    );
    return;
  }
  codeEl.textContent = code;
  try {
    // The generated global probe variables are declared with `var` in the
    // generated program; append a return to observe their final values.
    const fn = new Function(
      code +
        '\n;return {pInner: typeof pInner !== "undefined" ? pInner : null,' +
        ' pOuter: typeof pOuter !== "undefined" ? pOuter : null,' +
        ' pGlobal: typeof pGlobal !== "undefined" ? pGlobal : null,' +
        ' x: typeof x !== "undefined" ? x : null};',
    );
    const values = fn();
    setResult(
      `运行结果：pInner=${values.pInner}（内层 x=2 再 change+1），` +
        `pOuter=${values.pOuter}（外层局部 x=1），pGlobal=${values.pGlobal}（全局 x=3），` +
        `全局 x=${values.x}`,
      'ok',
    );
  } catch (error) {
    setResult('运行生成代码出错：' + error.message, 'err');
  }
});

// Load the nested demo on first open so the page is useful immediately.
loadState(buildNestedDemoState());
