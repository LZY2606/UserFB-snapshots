'use strict';

// Regression checks for the bridge-cleanup static review submodule.
// The bridge callee names below only exist inside this static model;
// no JavaScript or native bridge call is ever executed.

const review = require('../bridge-cleanup-review');

// --- small ESTree builders (local ASTs, no parser involved) ---

const id = (name) => ({ type: 'Identifier', name });
const lit = (value) => ({ type: 'Literal', value });
const call = (callee, args) => ({ type: 'CallExpression', callee: id(callee), arguments: args || [] });
const expr = (expression) => ({ type: 'ExpressionStatement', expression });
const constDecl = (name, init) => ({
    type: 'VariableDeclaration',
    kind: 'const',
    declarations: [{ type: 'VariableDeclarator', id: id(name), init }]
});
const ret = (argument) => ({ type: 'ReturnStatement', argument: argument || null });
const throwStmt = (argument) => ({ type: 'ThrowStatement', argument });
const block = (body) => ({ type: 'BlockStatement', body });
const ifStmt = (test, consequent, alternate) => ({
    type: 'IfStatement',
    test,
    consequent: block(consequent),
    alternate: alternate ? block(alternate) : null
});
const tryFinally = (tryBody, finallyBody) => ({
    type: 'TryStatement',
    block: block(tryBody),
    handler: null,
    finalizer: block(finallyBody)
});
const tryCatch = (tryBody, handlerBody) => ({
    type: 'TryStatement',
    block: block(tryBody),
    handler: { type: 'CatchClause', param: id('err'), body: block(handlerBody) },
    finalizer: null
});
const whileStmt = (test, body) => ({ type: 'WhileStatement', test, body: block(body) });
const awaitExpr = (argument) => ({ type: 'AwaitExpression', argument });
const callback = (body) => ({ type: 'FunctionExpression', async: true, params: [], body: block(body) });

// --- call configuration: two bridge call kinds + async placeholders ---

const config = {
    acquire: { callee: 'bridgeBorrow', success: 'acquire', failure: 'throw' },
    release: { callee: 'bridgeReturn', success: 'release', failure: 'none' },
    placeholders: [{ callee: 'asyncStep', success: 'none', failure: 'throw' }]
};
const failingRelease = {
    acquire: config.acquire,
    release: { callee: 'bridgeReturn', success: 'release', failure: 'throw' },
    placeholders: config.placeholders
};

// --- result predicates ---

const samePath = (a, b) => JSON.stringify(a) === JSON.stringify(b);
const hasFinding = (result, kind, reason, path) =>
    result.findings.some((f) => f.kind === kind && f.reason === reason && samePath(f.path, path));
const countFindings = (result, kind) => result.findings.filter((f) => f.kind === kind).length;
const hasExit = (result, kind, status, path) =>
    result.exits.some((e) => e.kind === kind && e.status === status && samePath(e.path, path));

async function run(check) {
    // 1. released normal exit (return and fallthrough)
    const releasedReturn = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        expr(call('bridgeReturn', [id('r')])),
        ret(null)
    ]));
    check(releasedReturn.resource === 'r', '正常退出： 资源名来自局部 const 绑定');
    check(samePath(releasedReturn.obligation.path, ['body', 'body', 0, 'declarations', 0, 'init']),
        '正常退出： 义务建立在借用调用的 AST 路径处');
    check(releasedReturn.clean && releasedReturn.findings.length === 0,
        '正常退出： 归还后的 return 没有漏还、重复归还或未知报告');
    check(hasExit(releasedReturn, 'return', 'released', ['body', 'body', 2]),
        '正常退出： return 出口处资源已归还');
    check(hasExit(releasedReturn, 'call-failure', 'none', ['body', 'body', 0, 'declarations', 0, 'init']),
        '正常退出： 获取失败的出口不建立归还义务');

    const releasedFallthrough = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        expr(call('bridgeReturn', [id('r')]))
    ]));
    check(releasedFallthrough.clean, 'fallthrough: 归还后自然结束没有任何报告');
    check(hasExit(releasedFallthrough, 'fallthrough', 'released', ['body']),
        'fallthrough: 正常 fallthrough 也算一个出口');

    await Promise.resolve();

    // 2. released in finally after an exceptional exit
    const finallyReleased = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        tryFinally(
            [expr(awaitExpr(call('asyncStep')))],
            [expr(call('bridgeReturn', [id('r')]))]
        )
    ]));
    check(finallyReleased.clean, '异常后归还： await 拒绝经 finally 归还后没有漏还报告');
    check(hasExit(finallyReleased, 'await-rejection', 'released',
        ['body', 'body', 1, 'block', 'body', 0, 'expression']),
        '异常后归还： try 中的拒绝出口先运行 finally 再离开');
    check(hasExit(finallyReleased, 'fallthrough', 'released', ['body']),
        '异常后归还： fallthrough 同样先运行 finally');

    // 3. release failure keeps the obligation open
    const releaseFailure = review.reviewCallback(failingRelease, callback([
        constDecl('r', call('bridgeBorrow')),
        expr(call('bridgeReturn', [id('r')])),
        ret(null)
    ]));
    check(hasFinding(releaseFailure, 'leak', 'resource-held-at-call-failure', ['body', 'body', 1, 'expression']),
        '归还失败： 归还调用的失败出口仍持有资源， 报告漏还');
    check(countFindings(releaseFailure, 'leak') === 1,
        '归还失败： 同一出口同一原因只报告一次');
    check(hasExit(releaseFailure, 'return', 'released', ['body', 'body', 2]),
        '归还失败： 归还成功路径在 return 处正常释放');

    // 4. a return/throw inside finally replaces the original exit
    const replaced = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        tryFinally([ret(lit(1))], [throwStmt(id('err'))])
    ]));
    check(!replaced.exits.some((e) => e.kind === 'return'),
        'finally 替换： try 里的 return 被 finally 的 throw 替换');
    check(hasExit(replaced, 'throw', 'held', ['body', 'body', 1, 'finalizer', 'body', 0]),
        'finally 替换： 实际出口是 finally 的 throw 且资源仍持有');
    check(hasFinding(replaced, 'leak', 'resource-held-at-throw', ['body', 'body', 1, 'finalizer', 'body', 0]),
        'finally 替换： 漏还报告落在 finally 的 throw 处');
    check(countFindings(replaced, 'leak') === 1,
        'finally 替换： 漏还按出口与原因去重');

    await Promise.resolve();

    // 5. await rejection before and after the release
    const rejectBefore = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        expr(awaitExpr(call('asyncStep'))),
        expr(call('bridgeReturn', [id('r')])),
        ret(null)
    ]));
    check(hasFinding(rejectBefore, 'leak', 'resource-held-at-await-rejection', ['body', 'body', 1, 'expression']),
        'await 拒绝（归还前）: 拒绝出口仍持有资源， 报告漏还');
    check(hasExit(rejectBefore, 'return', 'released', ['body', 'body', 3]),
        'await 拒绝（归还前）: await 成功路径继续归还后退出');

    const rejectAfter = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        expr(call('bridgeReturn', [id('r')])),
        expr(awaitExpr(call('asyncStep'))),
        ret(null)
    ]));
    check(rejectAfter.clean, 'await 拒绝（归还后）: 拒绝出口资源已归还， 没有报告');
    check(hasExit(rejectAfter, 'await-rejection', 'released', ['body', 'body', 2, 'expression']),
        'await 拒绝（归还后）: 占位异步调用不转移资源');

    // 6. effects and constructs that cannot be analysed while held
    const undeclared = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        expr(call('mystery')),
        expr(call('bridgeReturn', [id('r')]))
    ]));
    check(hasFinding(undeclared, 'unknown', 'undeclared-effect', ['body', 'body', 1, 'expression']),
        '无法分析： 未声明的可能抛出效果报告未知');

    const alias = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        constDecl('copy', id('r')),
        expr(call('bridgeReturn', [id('r')]))
    ]));
    check(hasFinding(alias, 'unknown', 'alias', ['body', 'body', 1, 'declarations', 0, 'init']),
        '无法分析： 资源别名报告未知');

    const loop = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        whileStmt(id('cond'), []),
        expr(call('bridgeReturn', [id('r')]))
    ]));
    check(hasFinding(loop, 'unknown', 'loop', ['body', 'body', 1]),
        '无法分析： 循环报告未知');

    const caught = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        tryCatch([expr(call('asyncStep'))], []),
        expr(call('bridgeReturn', [id('r')]))
    ]));
    check(hasFinding(caught, 'unknown', 'unsupported-catch', ['body', 'body', 1, 'handler']),
        '无法分析： 尚未支持的 catch 报告未知');

    const duplicate = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        constDecl('r', lit(0)),
        expr(call('bridgeReturn', [id('r')]))
    ]));
    check(hasFinding(duplicate, 'unknown', 'duplicate-binding', ['body', 'body', 1, 'declarations', 0]),
        '无法分析： 重复绑定报告未知');

    await Promise.resolve();

    // 7. unrelated statements after the release keep the old behaviour
    const afterRelease = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        expr(call('bridgeReturn', [id('r')])),
        expr(call('mystery')),
        ret(id('r'))
    ]));
    check(afterRelease.clean, '归还后： 无关语句保持旧 AST 处理行为， 不产生报告');

    // 8. one exit reached along several paths
    const multiPath = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        ifStmt(id('cond'), [expr(call('bridgeReturn', [id('r')]))], null),
        ret(null)
    ]));
    check(hasExit(multiPath, 'return', 'released', ['body', 'body', 2]) &&
        hasExit(multiPath, 'return', 'held', ['body', 'body', 2]),
        '多路径： 同一 return 出口沿归还与未归还两条路径到达');
    check(hasFinding(multiPath, 'leak', 'resource-held-at-return', ['body', 'body', 2]),
        '多路径： 一条路径归还过不能放行其他未归还路径');
    check(countFindings(multiPath, 'leak') === 1,
        '多路径： 同一出口同一原因去重后只报告一次');

    // 9. double release
    const doubleRelease = review.reviewCallback(config, callback([
        constDecl('r', call('bridgeBorrow')),
        expr(call('bridgeReturn', [id('r')])),
        expr(call('bridgeReturn', [id('r')]))
    ]));
    check(hasFinding(doubleRelease, 'double-release', 'already-released', ['body', 'body', 2, 'expression']),
        '重复归还： 第二次归还报告重复归还');
}

module.exports = { run };

if (require.main === module) {
    let count = 0;
    let failed = 0;
    run((condition, message) => {
        count += 1;
        if (condition) {
            console.log('ok ' + count + ' - ' + message);
        } else {
            failed += 1;
            console.error('not ok ' + count + ' - ' + message);
        }
    }).then(() => {
        console.log('target checks complete: ' + count + ' checks, ' + failed + ' failed');
        if (failed > 0) {
            process.exitCode = 1;
        }
    }).catch((error) => {
        console.error(error);
        process.exitCode = 1;
    });
}
