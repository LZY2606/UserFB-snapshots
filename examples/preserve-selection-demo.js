/* Interactive demo for morphdom's optional preserveSelection mode.
 * Loaded as a classic script after dist/morphdom.iife.js, which exposes
 * window.morphdom = { default: morphdom, captureSelection, collectBlock, ... }.
 */
(function () {
  'use strict';

  var bundle = window.morphdom || {};
  var morphdom = typeof bundle.default === 'function' ? bundle.default : bundle;
  var helpers = bundle;

  var editor = document.getElementById('editor');
  var logEl = document.getElementById('log');
  var beforeInfoEl = document.getElementById('before-info');
  var anchorInfoEl = document.getElementById('anchor-info');
  var focusInfoEl = document.getElementById('focus-info');
  var modeInfoEl = document.getElementById('mode-info');
  var preserveChk = document.getElementById('preserve-enabled');
  var anchorAffSel = document.getElementById('anchor-affinity');
  var focusAffSel = document.getElementById('focus-affinity');
  var controls = document.getElementById('controls');

  // Keep clicks on toolbar buttons from moving focus away from the editor so
  // the live Selection (and its anchor/focus) stays where the user left it.
  controls.addEventListener('mousedown', function (event) {
    if (event.target.closest && event.target.closest('button')) {
      event.preventDefault();
    }
  });

  var INTRO_TEXT = '把光标放在这段文字的任意位置，例如“选区”两个字中间，然后点击上方的格式按钮，观察光标是否回到同一逻辑文字处。';
  var DELETE_PART = '“选区”';
  var INSERT_PART = '【插入的文字】';
  var INSERT_CUT = 12;

  function escapeHTML(value) {
    return String(value)
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;');
  }

  // Targets are full editor-root HTML strings; morphdom's string path parses
  // them with the document's template/range support and then runs the normal
  // diff (no innerHTML rebuild of the live editor).
  function editorShell(innerMarkup) {
    return '<div id="editor" contenteditable="true" spellcheck="false">' + innerMarkup + '</div>';
  }

  function introBlock(text) {
    return '<p data-block="intro">' + escapeHTML(text) + '</p>';
  }

  function recipeBlock(variant) {
    if (variant === 'formatted') {
      return '<p data-block="recipe">今日菜单：' +
        '<span class="fmt-bold">红烧肉</span>、' +
        '<strong class="tag">清蒸鱼</strong> 和 ' +
        '<span class="fmt-em">时蔬</span>。</p>';
    }
    if (variant === 'changed-for-skip') {
      return '<p data-block="recipe">今日菜单：<strong>红烧肉（目标树里的新文字，回调跳过后不应出现）</strong>、' +
        '<span class="tag">清蒸鱼</span> 和 <em>时蔬</em>。</p>';
    }
    return '<p data-block="recipe">今日菜单：<strong>红烧肉</strong>、<span class="tag">清蒸鱼</span> 和 <em>时蔬</em>。</p>';
  }

  var LINES_BLOCK = '<p data-block="lines">第一行文字<br>第二行文字<br>第三行文字</p>';
  var WIDGET_ROW = '<div data-block="widget-row"><span contenteditable="false" class="widget">🎁 不可编辑挂件</span>' +
    '<span>挂件后面的可编辑文字</span></div>';

  function initialInner() {
    return [introBlock(INTRO_TEXT), recipeBlock('initial'), LINES_BLOCK, WIDGET_ROW].join('');
  }

  function splitIntroBlock() {
    // Slice the same UTF-16 string at fixed offsets so concatenation is exact.
    var cuts = [0, 7, 16, 28, 40, INTRO_TEXT.length];
    var spans = [];
    for (var i = 0; i < cuts.length - 1; i++) {
      spans.push('<span>' + escapeHTML(INTRO_TEXT.slice(cuts[i], cuts[i + 1])) + '</span>');
    }
    return '<p data-block="intro">' + spans.join('') + '</p>';
  }

  function insertIntroBlock() {
    return introBlock(INTRO_TEXT.slice(0, INSERT_CUT) + INSERT_PART + INTRO_TEXT.slice(INSERT_CUT));
  }

  function deleteIntroBlock() {
    return introBlock(INTRO_TEXT.replace(DELETE_PART, ''));
  }

  var TARGETS = {
    reset: function () { return editorShell(initialInner()); },
    format: function () {
      return editorShell([introBlock(INTRO_TEXT), recipeBlock('formatted'), LINES_BLOCK, WIDGET_ROW].join(''));
    },
    split: function () {
      return editorShell([splitIntroBlock(), recipeBlock('initial'), LINES_BLOCK, WIDGET_ROW].join(''));
    },
    merge: function () {
      return editorShell([introBlock(INTRO_TEXT), recipeBlock('initial'), LINES_BLOCK, WIDGET_ROW].join(''));
    },
    insert: function () {
      return editorShell([insertIntroBlock(), recipeBlock('initial'), LINES_BLOCK, WIDGET_ROW].join(''));
    },
    delete: function () {
      return editorShell([deleteIntroBlock(), recipeBlock('initial'), LINES_BLOCK, WIDGET_ROW].join(''));
    },
    reorder: function () {
      return editorShell([LINES_BLOCK, recipeBlock('initial'), introBlock(INTRO_TEXT), WIDGET_ROW].join(''));
    },
    crossmove: function () {
      var wrappedLines = '<div data-block="lines-box">' + LINES_BLOCK + '</div>';
      return editorShell([introBlock(INTRO_TEXT), recipeBlock('initial'), wrappedLines, WIDGET_ROW].join(''));
    },
    skip: function () {
      return editorShell([introBlock(INTRO_TEXT), recipeBlock('changed-for-skip'), LINES_BLOCK, WIDGET_ROW].join(''));
    }
  };

  function keyOf(node) {
    if (!node || node.nodeType !== 1 || typeof node.getAttribute !== 'function') {
      return undefined;
    }
    return node.getAttribute('data-block') || node.getAttribute('id') || undefined;
  }

  function getNodeKey(node) {
    return keyOf(node);
  }

  function currentOptions() {
    var options = { getNodeKey: getNodeKey };
    if (preserveChk.checked) {
      options.preserveSelection = {
        anchorAffinity: anchorAffSel.value,
        focusAffinity: focusAffSel.value
      };
    } else {
      options.preserveSelection = false;
    }
    return options;
  }

  function nearestKeyedBlock(node) {
    var element = node && node.nodeType === 1 ? node : (node && node.parentNode) || null;
    while (element) {
      var key = keyOf(element);
      if (key) {
        return { element: element, key: key };
      }
      if (element === editor) {
        break;
      }
      element = element.parentNode;
    }
    return { element: editor, key: keyOf(editor) || '(editor)' };
  }

  function describePoint(node, offset) {
    if (!node) {
      return '无端点';
    }
    var block = nearestKeyedBlock(node);
    var blockOffset = null;
    if (typeof helpers.collectBlock === 'function' && typeof helpers.pointToBlockOffset === 'function') {
      try {
        var collected = helpers.collectBlock(block.element);
        blockOffset = helpers.pointToBlockOffset(collected, node, offset);
      } catch (error) {
        blockOffset = '?';
      }
    }
    var where;
    if (node.nodeType === 3) {
      var value = node.nodeValue || '';
      var start = Math.max(0, offset - 6);
      var end = Math.min(value.length, offset + 6);
      var snippet = value.slice(start, end).replace(/\n/g, '↵');
      where = 'Text“' + snippet + '”@' + offset;
    } else if (node.nodeType === 1) {
      where = '<' + String(node.nodeName).toLowerCase() + '> 子节点索引 ' + offset;
    } else {
      where = 'nodeType=' + node.nodeType;
    }
    return 'block=' + block.key + (blockOffset == null ? '' : ' offset=' + blockOffset) + ' · ' + where;
  }

  function currentSelectionDescription() {
    var selection = document.getSelection ? document.getSelection() : null;
    if (!selection || selection.rangeCount === 0 || !selection.anchorNode) {
      return { anchor: '（编辑器外 / 无选区）', focus: '（编辑器外 / 无选区）', mode: '无 Selection' };
    }
    var inside = editor.contains(selection.anchorNode) || editor === selection.anchorNode;
    var reversed = false;
    try {
      var range = selection.getRangeAt(0);
      reversed = range.startContainer !== selection.anchorNode ||
        range.startOffset !== selection.anchorOffset;
    } catch (error) { /* ignore */ }
    return {
      anchor: describePoint(selection.anchorNode, selection.anchorOffset),
      focus: describePoint(selection.focusNode, selection.focusOffset),
      mode: (preserveChk.checked ? 'preserveSelection 开' : 'preserveSelection 关（默认行为）') +
        (inside ? '' : ' · 选区在更新根之外') +
        (reversed ? ' · 反向选区（anchor 在视觉后方）' : ' · 正向/折叠')
    };
  }

  function describeSnapshot(options) {
    if (!options.preserveSelection || typeof helpers.captureSelection !== 'function') {
      return '未启用 preserveSelection，不记录快照';
    }
    try {
      var snapshot = helpers.captureSelection(editor, getNodeKey, options.preserveSelection);
      if (!snapshot) {
        return '快照为 null（无选区 / 选区在根外 / 端点位于 contenteditable=false 子树 / 无 keyed 块）';
      }
      function chain(record) {
        return record.candidates.map(function (candidate) {
          return candidate.key + '+' + candidate.offset;
        }).join(' ← ');
      }
      return 'anchor: ' + chain(snapshot.anchor) + '\nfocus : ' + chain(snapshot.focus) +
        '\naffinity: anchor=' + snapshot.anchor.affinity + ', focus=' + snapshot.focus.affinity;
    } catch (error) {
      return '快照读取失败: ' + (error && error.message);
    }
  }

  function renderStatus(beforeText) {
    beforeInfoEl.textContent = beforeText;
    var desc = currentSelectionDescription();
    anchorInfoEl.textContent = desc.anchor;
    focusInfoEl.textContent = desc.focus;
    modeInfoEl.textContent = desc.mode;
  }

  var logCounter = 0;
  function logLine(action, detail, kind) {
    logCounter++;
    var li = document.createElement('li');
    var tag = document.createElement('span');
    tag.className = kind === 'skip' ? 'skip' : 'ok';
    tag.textContent = kind === 'skip' ? '[skip] ' : '[ok] ';
    li.appendChild(tag);
    li.appendChild(document.createTextNode('#' + logCounter + ' ' + action + ' — ' + detail));
    logEl.insertBefore(li, logEl.firstChild);
    while (logEl.childNodes.length > 12) {
      logEl.removeChild(logEl.lastChild);
    }
  }

  function runAction(name, targetHTML, extraOptions, logDetail) {
    var options = currentOptions();
    if (extraOptions) {
      Object.keys(extraOptions).forEach(function (key) {
        options[key] = extraOptions[key];
      });
    }

    var beforeText = describeSnapshot(options);
    var started = (window.performance && performance.now) ? performance.now() : Date.now();
    var returned;
    var error = null;
    try {
      returned = morphdom(editor, targetHTML, options);
    } catch (exception) {
      error = exception;
    }
    var elapsed = Math.round(((window.performance && performance.now) ? performance.now() : Date.now()) - started);

    if (error) {
      logLine(name, '抛出异常: ' + (error && error.message), 'skip');
      renderStatus(beforeText);
      throw error;
    }

    renderStatus(beforeText);
    var desc = currentSelectionDescription();
    var detail = logDetail || (desc.mode + ' / ' + elapsed + 'ms / root=' +
      (returned && returned.nodeName ? returned.nodeName.toLowerCase() : typeof returned));
    logLine(name, detail, extraOptions && extraOptions.onBeforeElUpdated ? 'skip' : 'ok');
  }

  function placeDemoCaret() {
    editor.focus();
    var target = null;
    var walker = document.createTreeWalker(editor, NodeFilter.SHOW_TEXT, null);
    var node;
    while ((node = walker.nextNode())) {
      if (node.nodeValue && node.nodeValue.indexOf('红烧肉') !== -1) {
        target = node;
        break;
      }
    }
    if (!target) {
      logLine('place-caret', '未找到“红烧肉”文本节点', 'skip');
      return;
    }
    var offset = target.nodeValue.indexOf('肉'); // caret between 烧 and 肉
    var selection = document.getSelection();
    selection.setBaseAndExtent(target, offset, target, offset);
    renderStatus(describeSnapshot(currentOptions()));
    logLine('place-caret', '光标已放到「红烧肉」中 offset=' + offset, 'ok');
  }

  // Wire buttons.
  document.getElementById('act-demo-selection').addEventListener('click', placeDemoCaret);
  document.getElementById('act-format').addEventListener('click', function () {
    runAction('format-tags', TARGETS.format(), null, 'strong/span/em 标签互换，块文本完全相同');
  });
  document.getElementById('act-split').addEventListener('click', function () {
    runAction('split-text', TARGETS.split(), null, 'intro 文本按 UTF-16 偏移拆成四个 span');
  });
  document.getElementById('act-merge').addEventListener('click', function () {
    runAction('merge-text', TARGETS.merge(), null, 'intro 合并回单个文本节点');
  });
  document.getElementById('act-insert').addEventListener('click', function () {
    runAction('insert-text', TARGETS.insert(), null, 'intro 插入「【插入的文字】」，公共前后缀映射');
  });
  document.getElementById('act-delete').addEventListener('click', function () {
    runAction('delete-text', TARGETS.delete(), null, 'intro 删除“选区”，替换区端点按 affinity 吸附');
  });
  document.getElementById('act-reorder').addEventListener('click', function () {
    runAction('reorder-blocks', TARGETS.reorder(), null, 'keyed 块重排：lines 移到最前');
  });
  document.getElementById('act-crossmove').addEventListener('click', function () {
    runAction('cross-parent-move', TARGETS.crossmove(), null, 'lines 块移入新的 data-block=lines-box 容器');
  });
  document.getElementById('act-skip').addEventListener('click', function () {
    runAction('callback-skip-recipe', TARGETS.skip(), {
      onBeforeElUpdated: function (fromEl) {
        if (fromEl && fromEl.nodeType === 1 && fromEl.getAttribute('data-block') === 'recipe') {
          return false; // 跳过整个 recipe 块：子树与文本保持原样
        }
        return undefined;
      }
    }, 'onBeforeElUpdated 对 recipe 返回 false，目标树的新文字不会落地');
  });
  document.getElementById('act-reset').addEventListener('click', function () {
    runAction('reset', TARGETS.reset(), null, '恢复初始演示内容');
  });

  [preserveChk, anchorAffSel, focusAffSel].forEach(function (element) {
    element.addEventListener('change', function () {
      renderStatus(describeSnapshot(currentOptions()));
    });
  });

  // Boot the initial editor content (this initial render is not a morph update).
  editor.innerHTML = initialInner();
  renderStatus('页面加载完成：请在编辑器中放置选区，或点击“放置示例光标”。');
  logLine('boot', '演示编辑器已初始化，morphdom preserveSelection 已就绪', 'ok');

  // Expose a small hook for automated smoke checks (jsdom / tests).
  window.PreserveSelectionDemo = {
    runAction: runAction,
    placeDemoCaret: placeDemoCaret,
    TARGETS: TARGETS,
    getSelectionDescription: currentSelectionDescription,
    options: currentOptions
  };
})();
