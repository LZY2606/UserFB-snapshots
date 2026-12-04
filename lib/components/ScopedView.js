"use strict";

/*
 * ScopedView — the media-context override panel.
 *
 * It is a real child of StyleEditor (same React tree, same onChange pipeline):
 * the read model comes from lib/utils/scoped.buildScopeModel over the analyzed
 * rules, and every write calls back into StyleEditor's scope handlers, which
 * use the scoped text surgery + the shared announceOnChange/output path.
 */

var React = require('react');
var stylize = require('../utils/stylize').default;
var cls = require('../utils/cls').default;

var useState = React.useState;
var useEffect = React.useEffect;

var classes = stylize('ScopedView', {
  root: {
    borderTop: '1px dashed silver',
    marginTop: 6,
    paddingTop: 6
  },
  header: {
    display: 'flex',
    alignItems: 'baseline',
    gap: 8,
    marginBottom: 4,
    flexWrap: 'wrap'
  },
  title: {
    fontWeight: 'bold',
    color: 'black'
  },
  scopeSelector: {
    color: 'rgb(0, 116, 232)',
    fontWeight: 'bold'
  },
  contextLine: {
    color: '#555',
    margin: '4px 0 8px'
  },
  branches: {
    display: 'flex',
    flexWrap: 'wrap',
    gap: 4,
    marginBottom: 8
  },
  branch: {
    font: 'inherit',
    fontSize: '12px',
    padding: '2px 8px',
    border: 'solid 1px #bbb',
    background: '#f6f6f6',
    color: 'black',
    cursor: 'pointer',
    borderRadius: 3
  },
  branchActive: {
    background: 'rgb(0, 116, 232)',
    borderColor: 'rgb(0, 116, 232)',
    color: 'white'
  },
  pathTag: {
    opacity: 0.7,
    marginLeft: 4
  },
  error: {
    border: 'solid 1px #d7b600',
    background: '#fff8d6',
    padding: '6px 8px',
    color: '#6b5200',
    borderRadius: 3,
    margin: '6px 0'
  },
  rows: {
    display: 'flex',
    flexDirection: 'column',
    gap: 6
  },
  row: {
    border: 'solid 1px #e3e3e3',
    borderRadius: 4,
    padding: '4px 8px',
    background: '#fcfcfc'
  },
  rowLocal: {
    borderColor: 'rgb(0, 116, 232)',
    background: '#f4f8ff'
  },
  rowHead: {
    display: 'flex',
    alignItems: 'center',
    gap: 8,
    flexWrap: 'wrap'
  },
  propName: {
    color: 'rgb(0, 116, 232)',
    fontWeight: 'bold'
  },
  effValue: {
    color: 'rgb(221, 0, 169)'
  },
  impBadge: {
    background: '#b00020',
    color: 'white',
    fontSize: '10px',
    padding: '0 4px',
    borderRadius: 3
  },
  sourceLine: {
    color: '#666',
    margin: '2px 0'
  },
  superseded: {
    color: '#b00020',
    margin: '2px 0',
    fontWeight: 'bold'
  },
  sourceList: {
    margin: '4px 0',
    paddingLeft: 8,
    borderLeft: '2px solid #e0e0e0',
    display: 'flex',
    flexDirection: 'column',
    gap: 1
  },
  sourceEntry: {
    color: '#777',
    whiteSpace: 'pre-wrap',
    wordBreak: 'break-all'
  },
  sourceRaw: {
    color: '#444'
  },
  sourceMeta: {
    marginLeft: 6,
    color: '#999'
  },
  ownerTag: {
    color: 'rgb(0, 116, 232)'
  },
  editor: {
    display: 'flex',
    alignItems: 'center',
    gap: 8,
    flexWrap: 'wrap',
    marginTop: 4
  },
  input: {
    font: 'inherit',
    fontSize: '12px',
    padding: '2px 4px',
    border: 'solid 1px #ccc',
    outline: 'solid 1px #ccc',
    outlineOffset: '-1px',
    minWidth: 120
  },
  button: {
    font: 'inherit',
    fontSize: '12px',
    padding: '2px 8px',
    border: 'solid 1px rgb(0, 116, 232)',
    background: 'white',
    color: 'rgb(0, 116, 232)',
    cursor: 'pointer',
    borderRadius: 3
  },
  buttonPrimary: {
    background: 'rgb(0, 116, 232)',
    color: 'white'
  },
  buttonDanger: {
    borderColor: '#b00020',
    color: '#b00020'
  },
  localText: {
    color: 'rgb(0, 116, 232)'
  },
  addForm: {
    marginTop: 10,
    borderTop: '1px dashed silver',
    paddingTop: 8,
    display: 'flex',
    gap: 8,
    alignItems: 'center',
    flexWrap: 'wrap'
  },
  addTitle: {
    fontWeight: 'bold'
  },
  hint: {
    color: '#999',
    marginTop: 8
  }
});

function sourceLabel(entry) {
  var where = entry.mediaPath && entry.mediaPath.length ? entry.mediaPath.join(' › ') : '根部';
  return where + ' · 规则 #' + entry.ruleIndex;
}

function stop(event) {
  // Keep panel events from reaching the root div's spread onChange handler.
  if (event && typeof event.stopPropagation === 'function') event.stopPropagation();
}

var ScopeRow = function (props) {
  var row = props.row;
  var localDecl = props.localDecl || null;
  var onCreate = props.onCreate;
  var onUpsert = props.onUpsert;
  var onRemove = props.onRemove;

  var hasLocal = !!localDecl;
  var draftState = useState(hasLocal ? localDecl.value : '');
  var draft = draftState[0];
  var setDraft = draftState[1];
  var impState = useState(hasLocal ? !!localDecl.important : false);
  var draftImportant = impState[0];
  var setDraftImportant = impState[1];

  // Follow externally committed values (controlled echo, branch round-trip).
  useEffect(function () {
    setDraft(hasLocal ? localDecl.value : '');
    setDraftImportant(hasLocal ? !!localDecl.important : false);
  }, [hasLocal, localDecl && localDecl.value, localDecl && localDecl.important]);

  var effective = row.effective;
  var winner = effective.source;
  var localSource = null;
  for (var i = 0; i < row.sources.length; i++) {
    if (row.sources[i].editorOwned) { localSource = row.sources[i]; break; }
  }
  var superseded = hasLocal && winner && winner.editorOwned === false;

  function commitValue(value) {
    if (!hasLocal) return;
    onUpsert(row.key, { value: value != null ? value : draft, important: draftImportant });
  }

  var children = [];

  children.push(React.createElement('div', { className: classes.rowHead, key: 'head' },
    React.createElement('span', { className: classes.propName, 'data-testid': 'row-property' }, row.name),
    effective.important && React.createElement('span', { className: classes.impBadge, 'data-testid': 'effective-important' }, '!important'),
    React.createElement('span', { className: classes.effValue, 'data-testid': 'effective-value', title: effective.value },
      '有效值: ' + (effective.value === '' ? '(空)' : effective.value))
  ));

  children.push(React.createElement('div', {
    className: classes.sourceLine,
    'data-testid': 'effective-source',
    key: 'src'
  }, '来源: ' + sourceLabel(winner) + (winner.editorOwned ? '（本面板规则）' : '')));

  if (superseded) {
    children.push(React.createElement('div', { className: classes.superseded, 'data-testid': 'local-superseded', key: 'warn' },
      '局部值 ' + (localDecl.value || '(空)') + (localDecl.important ? ' !important' : '') +
      ' 被 ' + sourceLabel(winner) + ' 的 ' + (winner.value || '(空)') + (winner.important ? ' !important' : '') + ' 压住'));
  }

  children.push(React.createElement('div', { className: classes.sourceList, 'data-testid': 'source-list', key: 'list' },
    row.sources.map(function (s, idx) {
      return React.createElement('div', {
        className: classes.sourceEntry,
        'data-testid': 'source-entry',
        key: row.key + '-src-' + idx
      },
        React.createElement('code', { className: classes.sourceRaw }, s.name + ': ' + s.rawValue),
        s.important ? React.createElement('strong', null, ' !important') : null,
        React.createElement('span', { className: classes.sourceMeta },
          ' [' + (s.mediaPath.length ? s.mediaPath.join(',') : 'root') + '] 规则#' + s.ruleIndex +
          (s.editorOwned ? React.createElement('span', { className: classes.ownerTag }, ' · 编辑器覆盖') : null))
      );
    })
  ));

  if (!hasLocal) {
    children.push(React.createElement('div', { className: classes.editor, key: 'edit' },
      React.createElement('button', {
        type: 'button',
        className: cls(classes.button, classes.buttonPrimary),
        'data-testid': 'create-override',
        'data-key': row.key,
        onClick: function (event) { stop(event); onCreate(row); }
      }, '局部覆盖（复制当前有效值' + (effective.important ? ' + !important' : '') + '）')));
  } else {
    children.push(React.createElement('div', { className: classes.editor, key: 'edit' },
      React.createElement('label', null,
        '局部值 ',
        React.createElement('input', {
          className: classes.input,
          type: 'text',
          'data-testid': 'local-value',
          value: draft,
          onChange: function (event) { stop(event); setDraft(event.target.value); },
          onBlur: function (event) { stop(event); commitValue(event.currentTarget.value); },
          onKeyDown: function (event) {
            if (event.key === 'Enter' && !event.shiftKey) {
              event.preventDefault();
              commitValue(event.currentTarget.value);
              if (event.currentTarget && event.currentTarget.blur) event.currentTarget.blur();
            }
          }
        })
      ),
      React.createElement('label', null,
        React.createElement('input', {
          type: 'checkbox',
          'data-testid': 'local-important',
          checked: draftImportant,
          onChange: function (event) {
            stop(event);
            var v = event.target.checked;
            setDraftImportant(v);
            onUpsert(row.key, { value: draft, important: v });
          }
        }),
        ' !important'
      ),
      React.createElement('span', { className: classes.localText, 'data-testid': 'local-value-text' },
        '局部: ' + (localDecl.value === '' ? '(空)' : localDecl.value) + (localDecl.important ? ' !important' : '')),
      React.createElement('button', {
        type: 'button',
        className: cls(classes.button, classes.buttonDanger),
        'data-testid': 'remove-override',
        'data-key': row.key,
        onClick: function (event) { stop(event); onRemove(row.key); }
      }, '撤回覆盖')
    ));
  }

  return React.createElement('div', {
    className: cls(classes.row, hasLocal && classes.rowLocal),
    'data-testid': 'scope-row',
    'data-key': row.key
  }, children);
};

var AddPropertyForm = function (props) {
  var onAdd = props.onAdd;
  var nameState = useState('');
  var name = nameState[0];
  var setName = nameState[1];
  var valueState = useState('');
  var value = valueState[0];
  var setValue = valueState[1];
  var impState = useState(false);
  var important = impState[0];
  var setImportant = impState[1];

  function submit(event) {
    if (event) stop(event);
    var trimmedName = name.trim();
    if (!trimmedName) return;
    onAdd({ name: trimmedName, value: value, important: important });
    setName('');
    setValue('');
    setImportant(false);
  }

  return React.createElement('div', { className: classes.addForm, 'data-testid': 'add-property-form' },
    React.createElement('span', { className: classes.addTitle }, '添加属性覆盖:'),
    React.createElement('input', {
      className: classes.input,
      type: 'text',
      'data-testid': 'add-property-name',
      placeholder: '属性名 (如 color / --Tone)',
      value: name,
      onChange: function (e) { stop(e); setName(e.target.value); },
      onKeyDown: function (e) { if (e.key === 'Enter') submit(e); }
    }),
    React.createElement('input', {
      className: classes.input,
      type: 'text',
      'data-testid': 'add-property-value',
      placeholder: '值',
      value: value,
      onChange: function (e) { stop(e); setValue(e.target.value); },
      onKeyDown: function (e) { if (e.key === 'Enter') submit(e); }
    }),
    React.createElement('label', null,
      React.createElement('input', {
        type: 'checkbox',
        'data-testid': 'add-property-important',
        checked: important,
        onChange: function (e) { stop(e); setImportant(e.target.checked); }
      }),
      ' !important'
    ),
    React.createElement('button', {
      type: 'button',
      className: cls(classes.button, classes.buttonPrimary),
      'data-testid': 'add-property-submit',
      onClick: submit
    }, '添加'),
    React.createElement('span', { className: classes.hint }, '每个上下文与选择器只保留一个编辑器规则；同名属性按普通 CSS 忽略大小写，-- 自定义属性保留大小写。')
  );
};

var ScopedView = function (props) {
  var model = props.model;
  var ledgerEntry = props.ledgerEntry || null;
  var onSelectPath = props.onSelectPath;
  var onCreate = props.onCreate;
  var onUpsert = props.onUpsert;
  var onRemove = props.onRemove;
  var onAdd = props.onAdd;

  var ledgerByKey = new Map();
  if (ledgerEntry && ledgerEntry.decls) {
    ledgerEntry.decls.forEach(function (d) { ledgerByKey.set(d.key, d); });
  }

  var branchButtons = [
    React.createElement('button', {
      key: 'branch-root',
      type: 'button',
      'data-testid': 'branch-root',
      className: cls(classes.branch, (!model.path || model.path.length === 0) && classes.branchActive),
      onClick: function (event) { stop(event); onSelectPath([]); }
    }, '整表（根部）', React.createElement('span', { className: classes.pathTag }, '[]'))
  ];

  (model.branches || []).forEach(function (b) {
    var active = model.path && model.path.length === b.path.length && b.path.every(function (v, i) { return model.path[i] === v; });
    branchButtons.push(React.createElement('button', {
      key: 'branch-' + b.path.join('-'),
      type: 'button',
      'data-testid': 'branch-' + b.path.join('-'),
      'data-path': b.path.join(','),
      className: cls(classes.branch, active && classes.branchActive),
      onClick: function (event) { stop(event); onSelectPath(b.path.slice()); }
    },
      React.createElement('span', { style: { paddingLeft: (b.depth * 12) + 'px' } }, b.condition),
      React.createElement('span', { className: classes.pathTag }, '[' + b.path.join(',') + ']')
    ));
  });

  var body;
  if (!model.ok) {
    body = React.createElement('div', { className: classes.error, 'data-testid': 'scope-locate-error', role: 'alert' },
      React.createElement('div', null, '⚠ 媒体上下文定位错误'),
      React.createElement('div', null, model.error),
      React.createElement('div', null, '该路径不存在，已禁止写入且不会回退到根部；请在上方选择一个有效分支。'));
  } else {
    body = React.createElement(React.Fragment, null,
      React.createElement('div', { className: classes.contextLine, 'data-testid': 'scope-context-line' },
        '当前上下文: ', model.contextLabel, ' · mediaPath [', model.path.join(', '), '] · 选择器 "', model.selector, '"'),
      React.createElement('div', { className: classes.rows, 'data-testid': 'scope-rows' },
        model.rows.map(function (row) {
          var owned = !!ledgerByKey.get(row.key);
          // Remount when ownership flips so the local editor seeds from the
          // copied effective value on the very first commit.
          return React.createElement(ScopeRow, {
            key: row.key + (owned ? '::local' : '::inherit'),
            row: row,
            localDecl: ledgerByKey.get(row.key) || null,
            onCreate: onCreate,
            onUpsert: onUpsert,
            onRemove: onRemove
          });
        })),
      React.createElement(AddPropertyForm, { onAdd: onAdd }));
  }

  return React.createElement('div', { className: classes.root, 'data-testid': 'scoped-view' },
    React.createElement('div', { className: classes.header },
      React.createElement('span', { className: classes.title }, '按媒体上下文编辑局部覆盖'),
      React.createElement('span', { className: classes.scopeSelector, 'data-testid': 'scope-selector' }, model.selector)),
    React.createElement('div', { className: classes.branches, 'data-testid': 'branch-switcher', role: 'tablist' }, branchButtons),
    body,
    React.createElement('div', { className: classes.hint },
      '合并规则: 根部及所选路径各级祖先中同选择器规则的直接声明，按源文件顺序收集；同名属性先比 !important，再取靠后者。其他媒体兄弟与更深分支不参与。'));
};

module.exports = ScopedView;
exports["default"] = ScopedView;
