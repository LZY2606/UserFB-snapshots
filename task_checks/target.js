'use strict';

/**
 * Regression fixture for the php-parser based static review entry
 * (src/review/looseEqualityReview.js).
 *
 * It exports an async `run(check)` consumed by task_review/js-driver.cjs (the
 * unified entry that counts the actually executed content assertions and
 * reports normal completion). When executed directly via
 * `bash task_checks/run.sh target` (`node task_checks/target.js`) it installs
 * a node:assert backed check and prints its own completion line.
 *
 * The PHP snippets below are local constants: the reviewer parses them with
 * php-parser's parseCode position option and never executes PHP.
 */

const assert = require('node:assert/strict');
const PHP = require('../src');
const reviewLooseComparisons = require('../src/review/looseEqualityReview');

/* ------------------------------------------------------------------ */
/* Local PHP 8 decision-function constants covering the required cases */
/* ------------------------------------------------------------------ */

// 1) 安全整数对照：两个受保护参数都被静态绑定的 is_int 守卫收窄为确定整数，
//    整数之间 == 与 === 在整个推断类型上等价，配置允许降级时通过。
const SAFE_INTEGER_PHP = `<?php
function safeIntegerCompare($a, $b) {
    if (is_int($a) && is_int($b)) {
        return $a == $b;
    }
    return false;
}
`;

// 2) 只有类型为 string 的一般比较：全限定 \is_string 守卫确实把两个参数
//    收窄为 string，但一般字符串仍可能按数值比较，不能仅因同型降级。
const STRING_ONLY_PHP = `<?php
function stringOnlyCompare($a, $b) {
    if (\\is_string($a) && \\is_string($b)) {
        return $a == $b ? true : false;
    }
    return false;
}
`;

// 3a) 不可确认名称绑定：命名空间名遮住 is_int（Acme\is_int 不是全局内建），
//     另一个是无法确认语义的普通调用；守卫事实按未知处理。
const UNBOUND_NAMESPACE_PHP = `<?php
function unboundNameCompare($a, $b) {
    if (Acme\\is_int($a) || isGuard($b)) {
        return $a != $b;
    }
    return false;
}
`;

// 3b) 动态调用遮住守卫：$check 是运行时变量，静态无法绑定到内建。
const DYNAMIC_GUARD_PHP = `<?php
function dynamicGuardCompare($a, $b) {
    $check = 'is_int';
    if ($check($a)) {
        return $a == $b;
    }
    return false;
}
`;

// 3c) 命名空间内的非限定 is_int 可能被命名空间内同名函数遮蔽，按未知处理。
const NAMESPACED_UQN_PHP = `<?php
namespace Generator;
function namespacedUqnCompare($a, $b) {
    if (is_int($a) && is_int($b)) {
        return $a == $b;
    }
    return false;
}
`;

// 3d) 全局作用域的非限定 is_int 静态绑定到 PHP 内建，作为 3c 的对照。
const GLOBAL_UQN_PHP = `<?php
function globalUqnCompare($a, $b) {
    if (is_int($a) && is_int($b)) {
        return $a == $b;
    }
    return false;
}
`;

// 4) 提前返回：守卫子句以否定的短路或结束函数，落到主返回时两个参数都
//    必然是 int（德摩根），主返回里的 != 可证明等价。
const EARLY_RETURN_PHP = `<?php
function earlyReturnCompare($a, $b) {
    if (!is_int($a) || !is_int($b)) {
        return false;
    }
    return $a != $b;
}
`;

// 5) 闭包未知：宽松比较位于闭包内部，闭包参数与外层受保护参数的绑定、
//    外层守卫事实都无法跨作用域确认，明确报告未知。
const CLOSURE_UNKNOWN_PHP = `<?php
function closureUnknownCompare($a, $b) {
    $compare = function ($x, $y) {
        return $x != $y;
    };
    return $compare($a, $b);
}
`;

// 5b) 箭头函数同样是作用域边界。
const ARROW_CLOSURE_PHP = `<?php
function arrowClosureCompare($a) {
    $arrow = fn($z) => $z == 1;
    return $arrow($a);
}
`;

// 6) 同一行两个比较：两个宽松比较在同一行，诊断必须各自指向比较自身范围
//    并带上各自的受保护参数编号。
const SAME_LINE_TWO_PHP = `<?php
function sameLineTwoCompare($a, $b, $c, $d) {
    return $a == $b || $c != $d;
}
`;

// 6b) 同一行两个被 string 守卫覆盖的比较：都不可降级，产生两条独立违规。
const SAME_LINE_STRING_PHP = `<?php
function sameLineStringCompare($a, $b, $c, $d) {
    if (is_string($a) && is_string($b) && is_string($c) && is_string($d)) {
        return $a == $b || $c != $d;
    }
    return false;
}
`;

// 普通展示代码：比较只出现在赋值/展示用的条件表达式里，不流向返回布尔，
// 可以继续使用原比较，审阅入口不应报告。
const DISPLAY_CODE_PHP = `<?php
function displayOnly($a, $b) {
    $label = $a == $b ? 'equal' : 'different';
    echo $label;
    return $label;
}
`;

// 混合分支：then 分支两侧整数事实只在该分支成立，else 分支不得继承。
const MIXED_BRANCH_PHP = `<?php
function mixedBranchCompare($a, $b) {
    if (is_int($a) && is_int($b)) {
        return $a == $b;
    } else {
        return $a == $b;
    }
}
`;

// 返回表达式内部的短路守卫：&& 左侧的 is_int 事实收窄右侧比较。
const SHORT_CIRCUIT_RETURN_PHP = `<?php
function shortCircuitReturnCompare($a, $b) {
    return is_int($a) && is_int($b) && $a == $b;
}
`;

// 跨文件隔离用的无守卫源码（与安全整数常量同名函数也不允许带入事实）。
const ISOLATED_PHP = `<?php
function isolatedCompare($a, $b) {
    return $a == $b;
}
`;

const CFG_SAFE = {
  functionName: 'safeIntegerCompare',
  protectedParameters: [1, 2],
  allowDowngrade: true,
  filename: 'safe-integer.php',
};

/** 用诊断范围从源码切出比较原文，验证范围指向比较自身。 */
function sliceRange(code, diagnostic) {
  if (!diagnostic.range) return null;
  const [startLine, startColumn, endLine, endColumn] = diagnostic.range;
  const lines = code.split('\n');
  return lines[startLine - 1].slice(startColumn, endColumn);
}

function runScenario(check, title, code, config, assertions) {
  const result = reviewLooseComparisons(code, config);
  // check() 调用紧贴真实生产入口的返回值与状态字段。
  check(
    result !== null && typeof result === 'object' && result.ok === true,
    `[${title}] 审阅入口应正常返回结果对象，实际 status=${result && result.status}`,
  );
  assertions(check, result, code);
  return result;
}

/**
 * Async-usable regression entry. The injected `check(condition, message)`
 * is the unified assertion sink (the task_review driver counts every call).
 * @param {(condition: boolean, message: string) => void} check
 */
async function run(check) {
  check(typeof reviewLooseComparisons === 'function', '静态审阅入口应以函数形式导出');
  check(
    typeof reviewLooseComparisons.analyzeTree === 'function',
    '审阅入口应同时导出 analyzeTree（用于 AST 无位置等复核路径）',
  );

  /* 1) 安全整数对照 -------------------------------------------------- */
  runScenario(check, '安全整数对照', SAFE_INTEGER_PHP, CFG_SAFE, (c, r, code) => {
    c(r.functionFound === true, '[安全整数] 应按配置找到函数 safeIntegerCompare');
    c(r.status === 'passed', `[安全整数] 两个确定整数且允许降级时状态应为 passed，实际 ${r.status}`);
    c(r.diagnostics.length === 1, `[安全整数] 应只有 1 条比较诊断，实际 ${r.diagnostics.length}`);
    const d = r.diagnostics[0];
    c(d.operator === '==', `[安全整数] 运算符应为 ==，实际 ${d.operator}`);
    c(d.verdict === 'safe-equivalent', `[安全整数] 等价判定应为 safe-equivalent，实际 ${d.verdict}（${d.reason}）`);
    c(d.equivalence === 'proven', '[安全整数] 严格与宽松相等应被证明等价');
    c(d.downgraded === true && d.gate === 'downgraded', '[安全整数] 配置允许时应标记为已降级');
    c(d.severity === 'info', `[安全整数] 降级诊断级别应为 info，实际 ${d.severity}`);
    c(d.parameter === 1 && Array.isArray(d.parameters) && d.parameters.join(',') === '1,2',
      `[安全整数] 应带受保护参数编号 #1/#2，实际 ${JSON.stringify(d.parameters)}`);
    c(d.inferredTypes.left === 'int' && d.inferredTypes.right === 'int',
      `[安全整数] 推断类型应为 int/int，实际 ${JSON.stringify(d.inferredTypes)}`);
    c(d.reason === 'both-operands-determined-integer', `[安全整数] 判定原因应为整数等价，实际 ${d.reason}`);
    c(sliceRange(code, d) === '$a == $b', `[安全整数] 诊断范围应切出比较自身 "$a == $b"，实际 ${JSON.stringify(sliceRange(code, d))}`);
    c(d.location.start.line === 4 && d.location.start.column === 15 && d.location.end.line === 4 && d.location.end.column === 23,
      `[安全整数] 诊断位置应指向第 4 行比较范围，实际 ${JSON.stringify(d.location)}`);
    c(r.counts.downgraded === 1 && r.counts.violations === 0, '[安全整数] 计数应记录 1 条降级、0 条违规');
  });

  // 1b) 同一整数证明，但配置不允许降级：宽松比较仍是阻断项。
  const strictPolicy = reviewLooseComparisons(SAFE_INTEGER_PHP, {
    ...CFG_SAFE,
    allowDowngrade: false,
    filename: 'safe-integer-strict.php',
  });
  check(strictPolicy.status === 'violations',
    `[配置降级开关] 不允许降级时整数宽松比较应判 violations，实际 ${strictPolicy.status}`);
  check(strictPolicy.diagnostics.length === 1, '[配置降级开关] 仍应报告该比较');
  const sp = strictPolicy.diagnostics[0];
  check(sp.verdict === 'safe-equivalent' && sp.downgraded === false && sp.gate === 'violation',
    '[配置降级开关] 等价证明不变，但配置未授权降级时应保持违规');
  check(sp.severity === 'warning', `[配置降级开关] 级别应为 warning，实际 ${sp.severity}`);

  /* 2) 只有类型为 string 的一般比较 ---------------------------------- */
  runScenario(check, '一般 string 比较', STRING_ONLY_PHP, {
    functionName: 'stringOnlyCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'string-only.php',
  }, (c, r, code) => {
    c(r.status === 'violations', `[string 一般比较] 同型 string 不可降级，状态应为 violations，实际 ${r.status}`);
    c(r.diagnostics.length === 1, `[string 一般比较] 应报告 1 条诊断，实际 ${r.diagnostics.length}`);
    const d = r.diagnostics[0];
    c(d.operator === '==', `[string 一般比较] 运算符应为 ==，实际 ${d.operator}`);
    c(d.inferredTypes.left === 'string' && d.inferredTypes.right === 'string',
      `[string 一般比较] 全限定 is_string 守卫应收窄为 string/string，实际 ${JSON.stringify(d.inferredTypes)}`);
    c(d.verdict === 'not-equivalent' && d.equivalence === 'not-proven',
      `[string 一般比较] 应判定不可证明等价，实际 ${d.verdict}/${d.equivalence}`);
    c(d.reason === 'general-string-may-compare-numerically',
      `[string 一般比较] 原因应为一般字符串可能按数值比较，实际 ${d.reason}`);
    c(/numeric/i.test(d.reasonText), `[string 一般比较] 说明应解释数值字符串风险，实际 ${d.reasonText}`);
    c(d.downgraded === false && d.gate === 'violation' && d.severity === 'error',
      '[string 一般比较] 即使配置允许降级也不得接受');
    c(d.code === 'UNSAFE_LOOSE_EQUALITY', `[string 一般比较] 诊断码应为 UNSAFE_LOOSE_EQUALITY，实际 ${d.code}`);
    c(sliceRange(code, d) === '$a == $b', `[string 一般比较] 三元条件中的比较范围应精确，实际 ${JSON.stringify(sliceRange(code, d))}`);
  });

  /* 3) 不可确认名称绑定 ---------------------------------------------- */
  runScenario(check, '命名空间遮罩守卫', UNBOUND_NAMESPACE_PHP, {
    functionName: 'unboundNameCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'unbound-namespace.php',
  }, (c, r, code) => {
    c(r.status === 'unknown', `[不可确认绑定] 名称被命名空间遮住时状态应为 unknown，实际 ${r.status}`);
    c(r.diagnostics.length === 1, `[不可确认绑定] 应报告 1 条诊断，实际 ${r.diagnostics.length}`);
    const d = r.diagnostics[0];
    c(d.operator === '!=', `[不可确认绑定] 运算符应为 !=，实际 ${d.operator}`);
    c(d.verdict === 'unknown' && d.gate === 'unknown' && d.severity === 'unknown',
      `[不可确认绑定] 应明确报告未知，实际 ${d.verdict}/${d.gate}/${d.severity}`);
    c(d.reason === 'guard-binding-unconfirmed', `[不可确认绑定] 原因应为守卫绑定不可确认，实际 ${d.reason}`);
    c(d.parameters.join(',') === '1,2', `[不可确认绑定] 仍应带上受保护参数编号，实际 ${JSON.stringify(d.parameters)}`);
    c(d.uncertainties.length === 1, `[不可确认绑定] 应记录 1 条遮蔽守卫事实，实际 ${d.uncertainties.length}`);
    c(d.uncertainties[0].reason === 'namespaced-name-shadowing-builtin',
      `[不可确认绑定] 遮蔽原因应为命名空间同名，实际 ${d.uncertainties[0].reason}`);
    c(String(d.uncertainties[0].callName).includes('Acme\\is_int'),
      `[不可确认绑定] 应指出被遮蔽的调用名 Acme\\is_int，实际 ${d.uncertainties[0].callName}`);
    c(d.downgraded === false, '[不可确认绑定] 未知情况下不得降级');
    c(sliceRange(code, d) === '$a != $b', `[不可确认绑定] 范围应切出 "$a != $b"，实际 ${JSON.stringify(sliceRange(code, d))}`);
  });

  const dynamic = reviewLooseComparisons(DYNAMIC_GUARD_PHP, {
    functionName: 'dynamicGuardCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'dynamic-guard.php',
  });
  check(dynamic.status === 'unknown', `[动态调用遮罩] 动态守卫应判 unknown，实际 ${dynamic.status}`);
  const dd = dynamic.diagnostics[0];
  check(dd && dd.reason === 'guard-binding-unconfirmed', '[动态调用遮罩] 应报告守卫绑定不可确认');
  check(dd.uncertainties.some((u) => u.reason === 'dynamic-call-may-be-type-guard'),
    `[动态调用遮罩] 应识别动态调用，实际 ${JSON.stringify(dd.uncertainties)}`);
  check(sliceRange(DYNAMIC_GUARD_PHP, dd) === '$a == $b', '[动态调用遮罩] 诊断范围仍应指向比较自身');

  const nsUqn = reviewLooseComparisons(NAMESPACED_UQN_PHP, {
    functionName: 'namespacedUqnCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'namespaced-uqn.php',
  });
  check(nsUqn.status === 'unknown', `[命名空间内非限定守卫] 应按未知处理，实际 ${nsUqn.status}`);
  check(nsUqn.diagnostics[0].uncertainties.some((u) => u.reason === 'unqualified-inside-namespace'),
    '[命名空间内非限定守卫] 应说明非限定名在命名空间内可能被遮蔽');

  const globalUqn = reviewLooseComparisons(GLOBAL_UQN_PHP, {
    functionName: 'globalUqnCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'global-uqn.php',
  });
  check(globalUqn.status === 'passed' && globalUqn.diagnostics[0].downgraded === true,
    `[全局非限定守卫对照] 全局作用域 is_int 应可绑定并降级，实际 ${globalUqn.status}`);
  check(globalUqn.diagnostics[0].inferredTypes.left === 'int',
    '[全局非限定守卫对照] 应收窄为 int');

  /* 4) 提前返回 ------------------------------------------------------- */
  runScenario(check, '提前返回', EARLY_RETURN_PHP, {
    functionName: 'earlyReturnCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'early-return.php',
  }, (c, r, code) => {
    c(r.status === 'passed', `[提前返回] 守卫子句收窄后主返回的 int/int 比较应通过，实际 ${r.status}`);
    c(r.diagnostics.length === 1, `[提前返回] 只应诊断主返回中的 1 个比较（return false 无比较），实际 ${r.diagnostics.length}`);
    const d = r.diagnostics[0];
    c(d.operator === '!=', `[提前返回] 运算符应为 !=，实际 ${d.operator}`);
    c(d.verdict === 'safe-equivalent' && d.downgraded === true,
      `[提前返回] 否定短路守卫后的事实应支持等价证明并降级，实际 ${d.verdict}/${d.downgraded}`);
    c(d.inferredTypes.left === 'int' && d.inferredTypes.right === 'int',
      `[提前返回] 德摩根收窄后应为 int/int，实际 ${JSON.stringify(d.inferredTypes)}`);
    c(d.location.start.line === 6, `[提前返回] 诊断应位于第 6 行的主返回，实际行 ${d.location.start.line}`);
    c(sliceRange(code, d) === '$a != $b', `[提前返回] 范围应切出 "$a != $b"，实际 ${JSON.stringify(sliceRange(code, d))}`);
  });

  /* 5) 闭包未知 ------------------------------------------------------ */
  runScenario(check, '闭包未知', CLOSURE_UNKNOWN_PHP, {
    functionName: 'closureUnknownCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'closure-unknown.php',
  }, (c, r, code) => {
    c(r.status === 'unknown', `[闭包未知] 闭包内比较应判 unknown，实际 ${r.status}`);
    c(r.diagnostics.length === 1, `[闭包未知] 应只有闭包内 1 条诊断，实际 ${r.diagnostics.length}`);
    const d = r.diagnostics[0];
    c(d.scope === 'closure' && d.code === 'CLOSURE_SCOPE_UNKNOWN',
      `[闭包未知] 诊断应标记 closure 作用域，实际 scope=${d.scope} code=${d.code}`);
    c(d.verdict === 'unknown' && d.reason === 'closure-scope-unconfirmed',
      `[闭包未知] 应报告闭包作用域绑定不可确认，实际 ${d.verdict}/${d.reason}`);
    c(Array.isArray(d.parameters) && d.parameters.length === 0 && d.parameter === null,
      `[闭包未知] 跨作用域无法确认受保护参数编号，应为空/null，实际 ${JSON.stringify(d.parameters)}/${d.parameter}`);
    c(r.counts.closureScoped === 1 && r.counts.returnedFlow === 0,
      `[闭包未知] 计数应归入 closureScoped，实际 ${JSON.stringify(r.counts)}`);
    c(sliceRange(code, d) === '$x != $y', `[闭包未知] 范围应指向闭包内比较自身，实际 ${JSON.stringify(sliceRange(code, d))}`);
  });

  const arrow = reviewLooseComparisons(ARROW_CLOSURE_PHP, {
    functionName: 'arrowClosureCompare',
    protectedParameters: [1],
    allowDowngrade: true,
    filename: 'arrow-closure.php',
  });
  check(arrow.status === 'unknown' && arrow.diagnostics[0].scope === 'closure',
    `[箭头函数边界] fn(...) => ... 内的比较也应按闭包未知处理，实际 ${arrow.status}`);

  /* 6) 同一行两个比较 ------------------------------------------------- */
  runScenario(check, '同一行两个比较', SAME_LINE_TWO_PHP, {
    functionName: 'sameLineTwoCompare',
    protectedParameters: [1, 2, 3, 4],
    allowDowngrade: true,
    filename: 'same-line.php',
  }, (c, r, code) => {
    c(r.diagnostics.length === 2, `[同行两比较] 应报告 2 条诊断，实际 ${r.diagnostics.length}`);
    const [d1, d2] = r.diagnostics;
    c(d1.id !== d2.id, '[同行两比较] 两条诊断应有不同 id');
    c(d1.location.start.line === 3 && d2.location.start.line === 3,
      `[同行两比较] 两条诊断都应在第 3 行，实际 ${d1.location.start.line}/${d2.location.start.line}`);
    c(d1.location.start.column < d2.location.start.column,
      `[同行两比较] 列位置应按源码顺序递增，实际 ${d1.location.start.column} < ${d2.location.start.column}`);
    c(d1.operator === '==' && d2.operator === '!=',
      `[同行两比较] 运算符顺序应为 ==  then !=，实际 ${d1.operator}/${d2.operator}`);
    c(d1.parameters.join(',') === '1,2' && d2.parameters.join(',') === '3,4',
      `[同行两比较] 参数编号应分别为 #1/#2 与 #3/#4，实际 ${JSON.stringify(d1.parameters)} 与 ${JSON.stringify(d2.parameters)}`);
    c(d1.parameter === 1 && d2.parameter === 3, '[同行两比较] 主受保护参数编号应分别为 1 和 3');
    c(sliceRange(code, d1) === '$a == $b', `[同行两比较] 第一条范围切出 ${JSON.stringify(sliceRange(code, d1))}`);
    c(sliceRange(code, d2) === '$c != $d', `[同行两比较] 第二条范围切出 ${JSON.stringify(sliceRange(code, d2))}`);
    c([d1.location, d2.location].every((l) => l.start.line !== null && l.end.column !== null),
      '[同行两比较] 位置应完整保留行列');
  });

  const sameLineString = reviewLooseComparisons(SAME_LINE_STRING_PHP, {
    functionName: 'sameLineStringCompare',
    protectedParameters: [1, 2, 3, 4],
    allowDowngrade: true,
    filename: 'same-line-string.php',
  });
  check(sameLineString.status === 'violations',
    `[同行 string 两比较] 两条 string 一般比较都应违规，实际 ${sameLineString.status}`);
  check(sameLineString.diagnostics.length === 2 &&
    sameLineString.diagnostics.every((d) => d.verdict === 'not-equivalent' && d.gate === 'violation'),
    '[同行 string 两比较] 两条都应判定不可等价且阻断');
  check(sameLineString.diagnostics[0].location.start.line === 4 &&
    sameLineString.diagnostics[1].location.start.line === 4,
    '[同行 string 两比较] 两条诊断应同在第 4 行且范围独立');

  /* 普通展示代码不应被报告 ------------------------------------------- */
  runScenario(check, '普通展示代码', DISPLAY_CODE_PHP, {
    functionName: 'displayOnly',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'display.php',
  }, (c, r) => {
    c(r.status === 'clean', `[展示代码] 非返回布尔流的比较不应报告，状态应为 clean，实际 ${r.status}`);
    c(r.diagnostics.length === 0, `[展示代码] 诊断数应为 0，实际 ${r.diagnostics.length}`);
    c(r.counts.comparisons === 0, '[展示代码] 计数应为 0');
  });

  /* 混合分支不继承单侧事实 ------------------------------------------- */
  runScenario(check, '混合分支', MIXED_BRANCH_PHP, {
    functionName: 'mixedBranchCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'mixed-branch.php',
  }, (c, r, code) => {
    c(r.diagnostics.length === 2, `[混合分支] then/else 各有 1 个比较，应共 2 条，实际 ${r.diagnostics.length}`);
    const [thenD, elseD] = r.diagnostics;
    c(thenD.location.start.line === 4 && elseD.location.start.line === 6,
      `[混合分支] 诊断应分别指向第 4、6 行，实际 ${thenD.location.start.line}/${elseD.location.start.line}`);
    c(thenD.verdict === 'safe-equivalent' && thenD.downgraded === true &&
      thenD.inferredTypes.left === 'int' && thenD.inferredTypes.right === 'int',
      '[混合分支] then 分支内双侧整数事实应支持降级');
    c(elseD.verdict === 'unknown' && elseD.downgraded === false,
      `[混合分支] else 分支不得继承 then 的整数事实，实际 verdict=${elseD.verdict} types=${JSON.stringify(elseD.inferredTypes)}`);
    c(elseD.inferredTypes.left === 'unknown' && elseD.inferredTypes.right === 'unknown',
      `[混合分支] else 分支类型应为未知，实际 ${JSON.stringify(elseD.inferredTypes)}`);
    c(sliceRange(code, thenD) === '$a == $b' && sliceRange(code, elseD) === '$a == $b',
      '[混合分支] 两条范围都应精确切出比较原文');
  });

  /* 返回表达式内的短路守卫 ------------------------------------------- */
  runScenario(check, '返回内短路', SHORT_CIRCUIT_RETURN_PHP, {
    functionName: 'shortCircuitReturnCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'short-circuit.php',
  }, (c, r, code) => {
    c(r.status === 'passed', `[短路逻辑] 返回表达式内 && 守卫应收窄右侧比较并通过，实际 ${r.status}`);
    c(r.diagnostics.length === 1, `[短路逻辑] 应只有 1 条比较诊断，实际 ${r.diagnostics.length}`);
    const d = r.diagnostics[0];
    c(d.verdict === 'safe-equivalent' && d.downgraded === true &&
      d.inferredTypes.left === 'int' && d.inferredTypes.right === 'int',
      `[短路逻辑] 右侧比较应获得左侧 is_int 事实，实际 ${JSON.stringify(d.inferredTypes)} ${d.verdict}`);
    c(sliceRange(code, d) === '$a == $b', '[短路逻辑] 范围应指向最右侧比较自身');
  });

  /* 一份文件的类型事实不带入另一份 ----------------------------------- */
  const isolated = reviewLooseComparisons(ISOLATED_PHP, {
    functionName: 'isolatedCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
    filename: 'isolated.php',
  });
  check(isolated.status === 'unknown', `[文件隔离] 新文件无守卫时不得继承安全整数文件的事实，实际 ${isolated.status}`);
  check(isolated.diagnostics[0].verdict === 'unknown' && isolated.diagnostics[0].downgraded === false,
    '[文件隔离] 无守卫文件的比较应保持未知且不降级');

  /* AST 无位置时保留未知位置 ----------------------------------------- */
  const treeWithoutPositions = PHP.parseCode(ISOLATED_PHP, 'no-position.php');
  check(treeWithoutPositions && treeWithoutPositions.kind === 'program', '[无位置] 应能用原库 parseCode 得到 AST');
  const noLoc = reviewLooseComparisons.analyzeTree(treeWithoutPositions, {
    functionName: 'isolatedCompare',
    protectedParameters: [1, 2],
    allowDowngrade: true,
  });
  check(noLoc.diagnostics.length === 1, '[无位置] 无位置 AST 仍应完成比较分析');
  const nl = noLoc.diagnostics[0];
  check(nl.range === null, '[无位置] 缺少 loc 时 range 应为 null');
  check(
    nl.location.start.line === null && nl.location.start.column === null &&
      nl.location.end.line === null && nl.location.end.column === null,
    `[无位置] 位置应保留为 null 而非编造，实际 ${JSON.stringify(nl.location)}`,
  );

  /* 错误解析沿用原库 ------------------------------------------------- */
  let parseError = null;
  try {
    reviewLooseComparisons('<?php function broken( {', {
      functionName: 'broken',
      protectedParameters: [1],
      filename: 'broken.php',
    });
  } catch (error) {
    parseError = error;
  }
  check(parseError instanceof SyntaxError,
    `[解析错误] 语法错误应沿用 php-parser 原生 SyntaxError 抛出，实际 ${parseError && parseError.constructor && parseError.constructor.name}`);
  check(parseError && typeof parseError.lineNumber === 'number' && /Parse Error/.test(parseError.message),
    `[解析错误] 原库错误应带行号与 Parse Error 消息，实际 ${parseError && parseError.message}`);
  check(parseError && parseError.fileName === 'broken.php',
    `[解析错误] 错误应保留传入文件名，实际 ${parseError && parseError.fileName}`);

  /* 配置校验 --------------------------------------------------------- */
  let configError = null;
  try {
    reviewLooseComparisons(SAFE_INTEGER_PHP, {
      functionName: 'safeIntegerCompare',
      protectedParameters: [9],
    });
  } catch (error) {
    configError = error;
  }
  check(configError && /protected parameter #9 does not exist/.test(configError.message),
    `[配置] 受保护参数编号超出函数形参数应明确报错，实际 ${configError && configError.message}`);

  // `<>` 是不等宽松运算符，php-parser 归一化为 !=，同样应被审阅。
  const angle = reviewLooseComparisons(
    '<?php\nfunction angleCompare($a, $b) {\n    if (is_int($a) && is_int($b)) {\n        return $a <> $b;\n    }\n    return false;\n}\n',
    { functionName: 'angleCompare', protectedParameters: [1, 2], allowDowngrade: true },
  );
  check(angle.status === 'passed' && angle.diagnostics[0].operator === '!=' &&
    angle.diagnostics[0].code === 'LOOSE_INEQUALITY',
    `[<> 运算符] <> 应按宽松不等 (!=) 审阅并可在整数证明下降级，实际 ${angle.status} ${angle.diagnostics[0] && angle.diagnostics[0].operator}`);
}

module.exports = { run };

/* 直接运行 `node task_checks/target.js`（task_checks/run.sh target）时，
   用 node:assert 执行同一套 run(check) 并报告断言数与完成状态。 */
if (require.main === module) {
  let executed = 0;
  const directCheck = (condition, message) => {
    executed += 1;
    assert.ok(condition, message);
  };
  run(directCheck)
    .then(() => {
      console.log(`TASK_CHECKS_COMPLETE checks=${executed}`);
    })
    .catch((error) => {
      console.error(error);
      process.exitCode = 1;
    });
}
