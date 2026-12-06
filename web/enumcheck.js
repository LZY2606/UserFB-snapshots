/*
 * enumcheck.js — 浏览器内的独立小域枚举核对器。
 *
 * 与 Go 端的区间压缩区域分析完全独立：这里直接按字段序遍历每一个具体
 * 完整配置（整数逐个取值、枚举逐个值），用标量条件逐行求值。
 * 只在小域（笛卡尔积 <= LIMIT）运行；大域的穷尽性由 Go 区域分析保证。
 * 纯逻辑、无 DOM，可在浏览器页面与 Node 沙箱中复用。
 */
(function (global) {
  'use strict';

  var LIMIT = 200000;

  function sortedFields(table) {
    return (table.fields || []).slice().sort(function (a, b) {
      return a.id < b.id ? -1 : a.id > b.id ? 1 : 0;
    });
  }

  function domainSize(f) {
    if (f.kind === 'integer') return Number(f.max) - Number(f.min) + 1;
    return (f.values || []).length;
  }

  function valueLists(fields, partial) {
    return fields.map(function (f) {
      if (partial && Object.prototype.hasOwnProperty.call(partial, f.id) && partial[f.id] !== undefined && partial[f.id] !== '') {
        return [partial[f.id]];
      }
      if (f.kind === 'integer') {
        var out = [];
        for (var v = Number(f.min); v <= Number(f.max); v++) out.push(v);
        return out;
      }
      return (f.values || []).slice().sort();
    });
  }

  // Direct scalar evaluation of one concrete config against all rows.
  function matchRows(table, fields, cfg) {
    var matched = [];
    table.rows.forEach(function (row, ri) {
      var ok = true;
      Object.keys(row.conditions || {}).forEach(function (fid) {
        if (!ok) return;
        var fi = fields.findIndex(function (f) { return f.id === fid; });
        if (fi < 0) { ok = false; return; }
        var f = fields[fi];
        var cond = row.conditions[fid];
        var val = cfg[fi];
        if (f.kind === 'integer') {
          var lo = cond[0], hi = cond[1];
          if (typeof val !== 'number' || val < lo || val > hi) ok = false;
        } else {
          if (cond.indexOf(val) < 0) ok = false;
        }
      });
      if (ok) matched.push(ri);
    });
    return matched;
  }

  function actionSet(table, matched) {
    var set = {};
    matched.forEach(function (ri) { set[table.rows[ri].action] = true; });
    return Object.keys(set).sort();
  }

  function enumerate(table, partial) {
    var fields = sortedFields(table);
    var lists = valueLists(fields, partial);
    var total = 1;
    lists.forEach(function (ls) { total *= ls.length; });

    var result = {
      eligible: total <= LIMIT,
      domainConfigs: total,
      enumerated: 0,
      minGap: null,
      minConflict: null,
      gapCount: 0,
      conflictCount: 0,
      possibleActions: {}
    };
    if (!result.eligible) {
      result.reason = '配置数 ' + total + ' 超过浏览器枚举阈值 ' + LIMIT + '；以 Go 区域分析为准';
      return result;
    }

    var cfg = new Array(fields.length);
    function dfs(fi) {
      if (fi === fields.length) {
        result.enumerated++;
        var matched = matchRows(table, fields, cfg);
        var actions = actionSet(table, matched);
        actions.forEach(function (a) { result.possibleActions[a] = true; });
        if (matched.length === 0) {
          result.gapCount++;
          if (!result.minGap) result.minGap = cfg.slice();
        } else if (actions.length >= 2) {
          result.conflictCount++;
          if (!result.minConflict) result.minConflict = cfg.slice();
        }
        return;
      }
      for (var i = 0; i < lists[fi].length; i++) {
        cfg[fi] = lists[fi][i];
        dfs(fi + 1);
      }
    }
    dfs(0);
    result.possibleActions = Object.keys(result.possibleActions).sort();
    return result;
  }

  global.RREnumCheck = {
    enumerate: enumerate,
    // Compare a JS enumeration against a Go Report DTO. Returns {ok, lines}.
    compareWithReport: function (table, report) {
      var br = enumerate(table, null);
      var lines = [];
      if (!br.eligible) return { ok: null, lines: [br.reason], brute: br };
      var goGap = report.minGap ? report.minGap.values : null;
      var goConflict = report.minConflict ? report.minConflict.values : null;
      var gapOk = JSON.stringify(br.minGap) === JSON.stringify(goGap);
      var conflictOk = JSON.stringify(br.minConflict) === JSON.stringify(goConflict);
      var goGapCount = Number(report.summary.gapConfigs);
      var goConflictCount = Number(report.summary.conflictConfigs);
      var countOk = br.gapCount === goGapCount && br.conflictCount === goConflictCount;
      lines.push('浏览器枚举 ' + br.enumerated + ' 个配置（逐值标量求值）');
      lines.push('最小缺口：JS ' + JSON.stringify(br.minGap) + ' / Go ' + JSON.stringify(goGap) + (gapOk ? ' 一致' : ' 不一致'));
      lines.push('最小冲突：JS ' + JSON.stringify(br.minConflict) + ' / Go ' + JSON.stringify(goConflict) + (conflictOk ? ' 一致' : ' 不一致'));
      lines.push('问题配置数：缺口 JS ' + br.gapCount + '/Go ' + goGapCount + '；冲突 JS ' + br.conflictCount + '/Go ' + goConflictCount + (countOk ? ' 一致' : ' 不一致'));
      return { ok: gapOk && conflictOk && countOk, lines: lines, brute: br };
    },
    compareWithPartial: function (table, partial, pr) {
      var br = enumerate(table, partial);
      var lines = [];
      if (!br.eligible) return { ok: null, lines: [br.reason], brute: br };
      var goGap = pr.gapWitness ? pr.gapWitness.values : null;
      var goConflict = pr.conflictWitness ? pr.conflictWitness.values : null;
      var gapOk = br.minGap === null ? !pr.gapPossible : JSON.stringify(br.minGap) === JSON.stringify(goGap);
      var conflictOk = br.minConflict === null ? !pr.conflictPossible : JSON.stringify(br.minConflict) === JSON.stringify(goConflict);
      var actionsOk = JSON.stringify(br.possibleActions) === JSON.stringify(pr.possibleActions);
      lines.push('partial 扩展枚举 ' + br.enumerated + ' 个配置');
      lines.push('可能动作：JS ' + JSON.stringify(br.possibleActions) + ' / Go ' + JSON.stringify(pr.possibleActions) + (actionsOk ? ' 一致' : ' 不一致'));
      lines.push('可能落空：JS=' + (br.gapCount > 0) + ' / Go=' + pr.gapPossible + '；最小见证 ' + JSON.stringify(br.minGap) + (gapOk ? ' 一致' : ' 不一致'));
      lines.push('可能冲突：JS=' + (br.conflictCount > 0) + ' / Go=' + pr.conflictPossible + '；最小见证 ' + JSON.stringify(br.minConflict) + (conflictOk ? ' 一致' : ' 不一致'));
      return { ok: gapOk && conflictOk && actionsOk, lines: lines, brute: br };
    }
  };
})(typeof window !== 'undefined' ? window : globalThis);
