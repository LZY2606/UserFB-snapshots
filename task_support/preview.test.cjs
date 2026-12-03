'use strict';

// task_support/preview.test.cjs
//
// Behavior coverage for the reversible command-preview feature added to the
// real Ace Editor (beginCommandPreview / previewCommand /
// finishCommandPreview) and for the integration with src/ext/prompt.js's
// commands panel. Runs under the existing mock DOM with the real Editor,
// EditSession, UndoManager and MockRenderer.
//
// Run: node task_support/run.cjs target

require('../src/test/mockdom');
// Enables the real multi-selection patches/commands (ace.js does this too).
require('../src/multi_select');

const assert = require('node:assert/strict');
const { group, check } = require('./run.cjs');

const { Editor } = require('../src/editor');
const { MockRenderer } = require('../src/test/mockrenderer');
const { EditSession } = require('../src/edit_session');
const { UndoManager } = require('../src/undomanager');
const { Range } = require('../src/range');
const promptModule = require('../src/ext/prompt');

/* ------------------------------------------------------------------ helpers */

function createEditor(text, options) {
    options = options || {};
    const session = new EditSession(text || '');
    const undoManager = new UndoManager();
    session.setUndoManager(undoManager);

    const renderer = new MockRenderer();
    // The prompt copies the main editor fontSize through the option forwarder,
    // which the upstream MockRenderer does not implement.
    renderer.getOption = function () { return 12; };
    renderer.setOption = function () {};
    renderer.showComposition = function () {};
    renderer.hideComposition = function () {};

    const editor = new Editor(renderer, session);
    renderer.destroy = function () {};
    if (options.readOnly)
        editor.setReadOnly(true);

    return { editor, session, undoManager, renderer, doc: session.doc };
}

function selectWholeLine(ctx) {
    const line = ctx.session.getLine(0);
    ctx.editor.selection.setSelectionRange(new Range(0, 0, 0, line.length));
    return ctx;
}

function selectionSnapshot(editor) {
    return JSON.parse(JSON.stringify(editor.selection.toJSON()));
}

function registerCommand(editor, command) {
    editor.commands.addCommand(command);
    return command;
}

function openCommandsPanel(editor) {
    // The palette keeps a module-level recently-used list; reset it so each
    // scenario navigates the same full command ordering.
    promptModule.prompt.commands.history = [];
    promptModule.prompt.commands(editor);
    return editor.cmdLine;
}

function pressPanelCommand(cmdLine, name) {
    return cmdLine.commands.exec(name, cmdLine);
}

function findEscCommand(cmdLine) {
    return Object.values(cmdLine.commands.commands).find(function (c) {
        return c && c.bindKey === 'Esc|Shift-Esc';
    });
}

// Move the popup selection with Down until the highlighted candidate is the
// requested command. Each row move drives editor.previewCommand synchronously.
function sweepPanelTo(cmdLine, editor, name, maxSteps) {
    maxSteps = maxSteps || 240;
    for (let i = 0; i < maxSteps; i++) {
        pressPanelCommand(cmdLine, 'Down');
        const current = editor.$commandPreview && editor.$commandPreview.lastCandidate;
        if (current && current.name === name)
            return true;
    }
    return false;
}

function dispatchKeyEvent(element, keyCode, extra) {
    const event = new global.Event('keydown', Object.assign({
        keyCode: keyCode,
        bubbles: true,
        cancelable: true
    }, extra || {}));
    element.dispatchEvent(event);
    return event;
}

function bodyOverlayCount() {
    return global.document.body.childNodes.length;
}

function destroyContext(ctx) {
    try {
        if (ctx.editor.cmdLine && typeof ctx.editor.cmdLine.destroy === 'function')
            ctx.editor.cmdLine.destroy();
    } catch (e) { /* panel teardown is best effort in the mock DOM */ }
    try { ctx.editor.destroy(); } catch (e) {}
}

/* ================================================================== isolation */

group('isolation', function () {
    check(typeof Editor.prototype.beginCommandPreview === 'function',
        'Editor.beginCommandPreview exists');
    check(typeof Editor.prototype.previewCommand === 'function',
        'Editor.previewCommand exists');
    check(typeof Editor.prototype.finishCommandPreview === 'function',
        'Editor.finishCommandPreview exists');

    // Basic open / no nesting / no session when closed.
    const basic = createEditor('ab');
    selectWholeLine(basic);
    check(basic.editor.beginCommandPreview() === true, 'first begin returns true');
    check(basic.editor.beginCommandPreview() === false, 'nested begin returns false');
    check(basic.editor.session === basic.session, 'EditSession object is kept');
    check(basic.editor.session.doc === basic.doc, 'Document object is kept');

    let changeCount = 0;
    basic.session.on('change', function () { changeCount++; });

    check(basic.editor.previewCommand('touppercase') === true, 'safe uppercase candidate runs');
    check(basic.session.getValue() === 'AB', 'candidate really edits the live EditSession');
    check(changeCount > 0, 'speculative edits emit real change notifications');
    check(basic.undoManager.$undoStack.length === 0 && basic.undoManager.$redoStack.length === 0,
        'preview edits do not enter the UndoManager branches');
    check(basic.undoManager.isAtBookmark(), 'clean mark is untouched');

    check(basic.editor.finishCommandPreview(false) === true, 'cancel finishes the preview');
    check(basic.session.getValue() === 'ab', 'cancel restores the original text');
    check(basic.editor.finishCommandPreview(false) === false, 'finish without active preview returns false');
    destroyContext(basic);

    // Two editors / sessions are fully independent.
    const a = createEditor('aa'); selectWholeLine(a);
    const b = createEditor('bb'); selectWholeLine(b);
    check(a.editor.beginCommandPreview() === true, 'editor A begins');
    check(b.editor.beginCommandPreview() === true, 'editor B begins');
    check(a.editor.previewCommand('touppercase') === true, 'A previews uppercase');
    check(a.session.getValue() === 'AA' && b.session.getValue() === 'bb',
        'preview on A does not touch B');
    check(b.editor.previewCommand('touppercase') === true, 'B previews uppercase');
    check(b.session.getValue() === 'BB' && a.session.getValue() === 'AA',
        'B preview does not touch A');
    check(a.editor.finishCommandPreview(false) === true, 'A cancels');
    check(a.session.getValue() === 'aa' && b.session.getValue() === 'BB',
        'cancelling A restores only A');
    check(b.editor.finishCommandPreview(false) === true, 'B cancels');
    check(b.session.getValue() === 'bb', 'B restores');
    destroyContext(a);
    destroyContext(b);

    // Command eligibility: missing / unsafe / readOnly / isAvailable all refuse
    // without invoking exec.
    const guard = createEditor('ab');
    selectWholeLine(guard);
    let execCalls = 0;
    registerCommand(guard.editor, {
        name: 'unsafeMutating',
        exec: function () { execCalls++; guard.session.doc.setValue('CHANGED'); }
    });
    registerCommand(guard.editor, {
        name: 'safeSpy',
        previewSafe: true,
        exec: function () { execCalls++; }
    });
    registerCommand(guard.editor, {
        name: 'unavailableSafe',
        previewSafe: true,
        isAvailable: function () { return false; },
        exec: function () { execCalls++; }
    });
    guard.editor.beginCommandPreview();
    check(guard.editor.previewCommand('no-such-command') === false, 'unknown command returns false');
    check(execCalls === 0, 'unknown command exec never called');
    check(guard.editor.previewCommand('unsafeMutating') === false, 'non-previewSafe command returns false');
    check(execCalls === 0, 'unsafe command exec never called');
    check(guard.editor.previewCommand('unavailableSafe') === false, 'isAvailable=false blocks preview');
    check(execCalls === 0, 'unavailable command exec never called');

    guard.editor.setReadOnly(true);
    check(guard.editor.previewCommand('touppercase') === false, 'readOnly blocks safe command');
    check(guard.session.getValue() === 'ab', 'readOnly refusal leaves text unchanged');
    guard.editor.setReadOnly(false);
    check(guard.editor.previewCommand('touppercase') === true, 'readOnly restored allows preview');
    guard.editor.finishCommandPreview(false);
    check(guard.session.getValue() === 'ab', 'guard session restored');
    destroyContext(guard);

    // Every candidate starts from the same begin snapshot: switching candidates
    // rolls the previous one back first.
    const reset = createEditor('aBc');
    selectWholeLine(reset);
    registerCommand(reset.editor, {
        name: 'candidateAAA',
        previewSafe: true,
        exec: function (ed) { ed.session.replace(ed.selection.getRange(), 'AAA'); }
    });
    registerCommand(reset.editor, {
        name: 'candidateBBB',
        previewSafe: true,
        exec: function (ed) { ed.session.replace(ed.selection.getRange(), 'BBB'); }
    });
    reset.editor.beginCommandPreview();
    check(reset.editor.previewCommand('touppercase') === true, 'upper candidate');
    check(reset.session.getValue() === 'ABC', 'upper shows ABC');
    check(reset.editor.previewCommand('tolowercase') === true, 'lower candidate');
    check(reset.session.getValue() === 'abc', 'lower shows abc from the base snapshot');
    check(reset.editor.previewCommand('candidateAAA') === true, 'custom A candidate');
    check(reset.session.getValue() === 'AAA', 'custom A replaces base selection');
    check(reset.editor.previewCommand('candidateBBB') === true, 'custom B candidate rolls A back');
    check(reset.session.getValue() === 'BBB', 'custom B runs from pristine base, not from A result');
    check(reset.editor.finishCommandPreview(false) === true, 'cancel custom candidates');
    check(reset.session.getValue() === 'aBc', 'base text restored after candidate switching');
    destroyContext(reset);

    // A candidate that returns false after mutating is fully rolled back and
    // leaves no current candidate.
    const failed = createEditor('ab');
    selectWholeLine(failed);
    registerCommand(failed.editor, {
        name: 'returnsFalseAfterEdit',
        previewSafe: true,
        exec: function (ed) {
            ed.session.replace(ed.selection.getRange(), 'ZZ');
            return false;
        }
    });
    failed.editor.beginCommandPreview();
    check(failed.editor.previewCommand('returnsFalseAfterEdit') === false, 'false candidate reports false');
    check(failed.session.getValue() === 'ab', 'failed candidate mutations rolled back');
    check(failed.editor.$commandPreview.lastCandidate === null, 'no current candidate after failure');
    check(failed.editor.finishCommandPreview(false) === true, 'cancel after failed candidate');
    check(failed.session.getValue() === 'ab', 'still original text');
    destroyContext(failed);

    // A safe command that mutates first and then throws must not leave residue;
    // the error propagates to the caller after rollback.
    const throwing = createEditor('ab');
    selectWholeLine(throwing);
    registerCommand(throwing.editor, {
        name: 'mutateThenThrow',
        previewSafe: true,
        exec: function (ed) {
            ed.session.replace(ed.selection.getRange(), '残留');
            throw new Error('candidate-boom');
        }
    });
    throwing.editor.beginCommandPreview();
    let thrownError = null;
    try {
        throwing.editor.previewCommand('mutateThenThrow');
    } catch (err) {
        thrownError = err;
    }
    check(!!thrownError && thrownError.message === 'candidate-boom', 'throwing candidate rethrows');
    check(throwing.session.getValue() === 'ab', 'throwing candidate content rolled back');
    check(!!throwing.editor.$commandPreview, 'preview session stays open after candidate throw');
    check(throwing.editor.$commandPreview.lastCandidate === null, 'no current candidate after throw');
    check(throwing.editor.finishCommandPreview(false) === true, 'preview can still be cancelled');
    check(throwing.session.getValue() === 'ab', 'no residual content from throwing command');
    destroyContext(throwing);

    // Macro recording is not touched by speculative candidates.
    const macro = createEditor('ab');
    selectWholeLine(macro);
    macro.editor.commands.toggleRecording(macro.editor);
    macro.editor.beginCommandPreview();
    for (let i = 0; i < 10; i++)
        macro.editor.previewCommand(i % 2 ? 'tolowercase' : 'touppercase');
    check(macro.editor.commands.macro.length === 0, 'ten preview candidates record no macro entries');
    check(macro.editor.finishCommandPreview(false) === true, 'cancel recorded-preview');
    check(macro.editor.commands.recording === true, 'recording still active after cancel');
    check(macro.session.getValue() === 'ab', 'macro scenario text restored');
    macro.editor.commands.toggleRecording(macro.editor);
    destroyContext(macro);

    // Multi-range selection including direction is snapshotted and restored.
    const multi = createEditor('ab cd ef');
    multi.editor.selection.addRange(new Range(0, 0, 0, 2));
    multi.editor.selection.addRange(new Range(0, 3, 0, 5));
    // Add a backwards oriented range as the active selection.
    multi.editor.selection.fromJSON([
        { start: { row: 0, column: 0 }, end: { row: 0, column: 2 }, isBackwards: false },
        { start: { row: 0, column: 3 }, end: { row: 0, column: 5 }, isBackwards: true }
    ]);
    const beforeMulti = selectionSnapshot(multi.editor);
    check(Array.isArray(beforeMulti) && beforeMulti.length === 2, 'two ranges captured');
    multi.editor.beginCommandPreview();
    multi.editor.previewCommand('touppercase');
    check(multi.session.getValue() === 'AB CD ef', 'multi-select candidate transforms ranges');
    multi.editor.finishCommandPreview(false);
    const afterMulti = selectionSnapshot(multi.editor);
    check(JSON.stringify(afterMulti) === JSON.stringify(beforeMulti),
        'all ranges and directions restored exactly');
    check(multi.session.getValue() === 'ab cd ef', 'multi-select text restored');
    destroyContext(multi);
});

/* ==================================================================== commit */

group('commit', function () {
    // The headline history/redo scenario from the task:
    // insert x normally, undo -> ab with redo available; preview upper/lower
    // and cancel; redo must still reproduce the original x insertion.
    const history = createEditor('ab');
    history.editor.selection.moveCursorTo(0, 2);
    history.editor.clearSelection();
    check(history.editor.execCommand('insertstring', 'x') === true, 'normal insert x');
    history.session.markUndoGroup();
    check(history.session.getValue() === 'abx', 'x inserted at end');
    history.undoManager.undo();
    check(history.session.getValue() === 'ab', 'undo returns to ab');
    check(history.undoManager.canRedo() === true, 'redo branch available');

    selectWholeLine(history);
    check(history.editor.beginCommandPreview() === true, 'begin preview over ab');
    check(history.editor.previewCommand('touppercase') === true, 'preview uppercase');
    check(history.session.getValue() === 'AB', 'uppercase preview shown');
    check(history.editor.previewCommand('tolowercase') === true, 'preview lowercase');
    check(history.session.getValue() === 'ab', 'lowercase preview from base');
    check(history.editor.finishCommandPreview(false) === true, 'cancel preview');
    check(history.session.getValue() === 'ab', 'text still ab after cancel');
    check(history.undoManager.canRedo() === true, 'old redo branch survived preview cancel');
    history.undoManager.redo();
    check(history.session.getValue() === 'abx', 'redo reproduces the original x insertion');
    destroyContext(history);

    // Confirming a preview commits through CommandManager: one undo step and
    // the old redo branch is invalidated by the new edit per normal rules.
    const commit = createEditor('ab');
    commit.editor.selection.moveCursorTo(0, 2);
    commit.editor.clearSelection();
    commit.editor.execCommand('insertstring', 'x');
    commit.session.markUndoGroup();
    commit.undoManager.undo();
    check(commit.session.getValue() === 'ab' && commit.undoManager.canRedo(), 'setup: ab with x redo');

    selectWholeLine(commit);
    const undoGroupsAtBegin = commit.undoManager.$undoStack.length;
    check(commit.editor.beginCommandPreview() === true, 'begin second preview');
    check(commit.editor.previewCommand('touppercase') === true, 'uppercase candidate');
    check(commit.editor.finishCommandPreview(true) === true, 'confirm returns true');
    check(commit.session.getValue() === 'AB', 'confirmed text is AB');
    check(commit.editor.$commandPreview === null, 'preview session closed after commit');
    check(commit.undoManager.$undoStack.length === undoGroupsAtBegin + 1,
        'whole transform recorded as exactly one undo group');
    check(commit.undoManager.$redoStack.length === 0,
        'commit cleared the old x redo branch per normal new-edit rules');
    // The committed selection follows the command's normal result.
    const sel = commit.editor.selection.getRange();
    check(sel.start.row === 0 && sel.start.column === 0 && sel.end.row === 0 && sel.end.column === 2,
        'confirmed selection is the command normal selection (0,0)-(0,2)');

    commit.undoManager.undo();
    check(commit.session.getValue() === 'ab', 'one undo returns to ab');
    check(commit.undoManager.canRedo() === true, 'redo available for the new uppercase step');
    commit.undoManager.redo();
    check(commit.session.getValue() === 'AB', 'redo reapplies uppercase (old x branch gone)');
    destroyContext(commit);

    // Confirm with no successful candidate behaves like cancel and records
    // nothing.
    const noCandidate = createEditor('ab');
    selectWholeLine(noCandidate);
    const groupsBefore = noCandidate.undoManager.$undoStack.length;
    noCandidate.editor.beginCommandPreview();
    check(noCandidate.editor.previewCommand('missing-candidate') === false, 'invalid candidate');
    check(noCandidate.editor.finishCommandPreview(true) === true, 'confirm without candidate cleans up');
    check(noCandidate.session.getValue() === 'ab', 'no-candidate confirm keeps base text');
    check(noCandidate.undoManager.$undoStack.length === groupsBefore, 'no history added');
    destroyContext(noCandidate);

    // Macro: ten cancelled candidates record nothing; one confirmed candidate
    // records exactly the final command and its arguments.
    const macro = createEditor('ab');
    selectWholeLine(macro);
    macro.editor.commands.toggleRecording(macro.editor);
    macro.editor.beginCommandPreview();
    for (let i = 0; i < 10; i++)
        macro.editor.previewCommand(i % 2 ? 'tolowercase' : 'touppercase');
    check(macro.editor.finishCommandPreview(false) === true, 'cancel ten candidates');
    check(macro.editor.commands.macro.length === 0, 'cancelled candidates add no macro items');

    macro.editor.beginCommandPreview();
    check(macro.editor.previewCommand('touppercase') === true, 'preview final candidate');
    check(macro.editor.finishCommandPreview(true) === true, 'confirm final candidate');
    check(macro.editor.commands.macro.length === 1, 'confirmation adds exactly one macro entry');
    check(macro.editor.commands.macro[0][0].name === 'touppercase', 'macro records the final command name');
    check(macro.session.getValue() === 'AB', 'macro flow committed AB');
    macro.editor.commands.toggleRecording(macro.editor);
    destroyContext(macro);

    // Arguments of the last successful candidate are passed to the formal
    // execution and recorded in the macro.
    const argsCtx = createEditor('ab');
    selectWholeLine(argsCtx);
    let receivedArgs = null;
    registerCommand(argsCtx.editor, {
        name: 'argSafe',
        previewSafe: true,
        exec: function (ed, args) {
            receivedArgs = args;
            ed.session.replace(ed.selection.getRange(), 'ARG');
        }
    });
    argsCtx.editor.commands.toggleRecording(argsCtx.editor);
    argsCtx.editor.beginCommandPreview();
    check(argsCtx.editor.previewCommand('argSafe', { tag: 'final', n: 7 }) === true,
        'preview with args');
    check(receivedArgs && receivedArgs.tag === 'final' && receivedArgs.n === 7,
        'preview received the candidate arguments');
    check(argsCtx.editor.finishCommandPreview(true) === true, 'confirm with args');
    check(receivedArgs && receivedArgs.tag === 'final', 'formal commit received the same args');
    check(argsCtx.editor.commands.macro.length === 1, 'one macro entry for arg command');
    check(JSON.stringify(argsCtx.editor.commands.macro[0][1]) === JSON.stringify({ tag: 'final', n: 7 }),
        'macro stores the final command arguments');
    argsCtx.editor.commands.toggleRecording(argsCtx.editor);
    destroyContext(argsCtx);

    // Re-check executability at commit time: if the command became unavailable
    // after the preview, the state is restored and false is returned without a
    // formal exec.
    const lateGuard = createEditor('ab');
    selectWholeLine(lateGuard);
    let formalExecCalls = 0;
    const lateCmd = registerCommand(lateGuard.editor, {
        name: 'lateSafe',
        previewSafe: true,
        isAvailable: function () { return !lateGuard.lateUnavailable; },
        exec: function () { formalExecCalls++; }
    });
    lateGuard.editor.beginCommandPreview();
    check(lateGuard.editor.previewCommand('lateSafe') === true, 'preview while available');
    const execCallsAfterPreview = formalExecCalls;
    lateGuard.lateUnavailable = true;
    const historyBeforeLate = JSON.stringify({
        u: lateGuard.undoManager.$undoStack.length,
        r: lateGuard.undoManager.$redoStack.length
    });
    check(lateGuard.editor.finishCommandPreview(true) === false, 'commit returns false when unavailable');
    check(lateGuard.session.getValue() === 'ab', 'unavailable commit restores text');
    check(formalExecCalls === execCallsAfterPreview, 'command exec not invoked for the rejected formal commit');
    check(JSON.stringify({
        u: lateGuard.undoManager.$undoStack.length,
        r: lateGuard.undoManager.$redoStack.length
    }) === historyBeforeLate, 'history restored after unavailable commit');
    check(lateGuard.editor.finishCommandPreview(false) === false, 'preview already torn down');
    destroyContext(lateGuard);

    // Commit-time command returning false after partial edits restores text,
    // history and the macro.
    const commitFalse = createEditor('ab');
    selectWholeLine(commitFalse);
    commitFalse.editor.commands.toggleRecording(commitFalse.editor);
    let flakyCalls = 0;
    registerCommand(commitFalse.editor, {
        name: 'flakyFalse',
        previewSafe: true,
        exec: function (ed) {
            flakyCalls++;
            ed.session.replace(ed.selection.getRange(), flakyCalls === 1 ? 'X' : 'Y');
            return flakyCalls === 1 ? true : false;
        }
    });
    commitFalse.editor.beginCommandPreview();
    check(commitFalse.editor.previewCommand('flakyFalse') === true, 'speculative run succeeds');
    const macroLenBeforeFail = commitFalse.editor.commands.macro.length;
    check(commitFalse.editor.finishCommandPreview(true) === false, 'failed commit returns false');
    check(commitFalse.session.getValue() === 'ab', 'partial commit edits rolled back');
    check(commitFalse.editor.commands.macro.length === macroLenBeforeFail, 'macro entry from failed commit removed');
    check(flakyCalls === 2, 'candidate ran once for preview and once for commit');
    check(commitFalse.editor.finishCommandPreview(false) === false, 'no preview remains');
    commitFalse.editor.commands.toggleRecording(commitFalse.editor);
    destroyContext(commitFalse);

    // Commit-time throw after partial mutation restores everything and rethrows.
    const commitThrow = createEditor('ab');
    selectWholeLine(commitThrow);
    commitThrow.editor.commands.toggleRecording(commitThrow.editor);
    let throwCalls = 0;
    registerCommand(commitThrow.editor, {
        name: 'flakyThrow',
        previewSafe: true,
        exec: function (ed) {
            throwCalls++;
            ed.session.replace(ed.selection.getRange(), throwCalls === 1 ? 'X' : 'YY');
            if (throwCalls === 2)
                throw new Error('commit-boom');
        }
    });
    commitThrow.editor.beginCommandPreview();
    check(commitThrow.editor.previewCommand('flakyThrow') === true, 'speculative run succeeds');
    const macroLenBeforeThrow = commitThrow.editor.commands.macro.length;
    let commitError = null;
    try {
        commitThrow.editor.finishCommandPreview(true);
    } catch (err) {
        commitError = err;
    }
    check(!!commitError && commitError.message === 'commit-boom', 'commit error rethrown');
    check(commitThrow.session.getValue() === 'ab', 'throwing commit content rolled back');
    check(commitThrow.editor.commands.macro.length === macroLenBeforeThrow, 'macro cleaned after throwing commit');
    check(throwCalls === 2, 'exec attempted for the formal commit');
    commitThrow.editor.commands.toggleRecording(commitThrow.editor);
    destroyContext(commitThrow);

    // Ordinary commands and multi-select editing still use the normal path.
    const ordinary = createEditor('ab cd');
    ordinary.editor.selection.addRange(new Range(0, 0, 0, 2));
    ordinary.editor.selection.addRange(new Range(0, 3, 0, 5));
    check(ordinary.editor.execCommand('touppercase') === true, 'ordinary uppercase command executes');
    check(ordinary.session.getValue() === 'AB CD', 'multi-select forEach transform still works');
    ordinary.undoManager.undo(ordinary.session);
    check(ordinary.session.getValue() === 'ab cd', 'ordinary multi-select undo works');
    destroyContext(ordinary);

    // Macro replay still goes through CommandManager.exec unchanged.
    const replayCtx = createEditor('ab');
    selectWholeLine(replayCtx);
    replayCtx.editor.commands.macro = [
        [replayCtx.editor.commands.commands['touppercase'], undefined]
    ];
    replayCtx.editor.commands.replay(replayCtx.editor);
    check(replayCtx.session.getValue() === 'AB', 'macro replay applies the recorded command');
    check(replayCtx.undoManager.$undoStack.length === 1, 'replayed macro records one history step');
    destroyContext(replayCtx);
});

/* ================================================================ lifecycle */

group('lifecycle', function () {
    // Cancel restores scroll position and a backwards selection direction.
    const restore = createEditor('ab');
    restore.session.setScrollTop(42);
    restore.renderer.scrollTop = 77;
    restore.editor.selection.setSelectionRange(new Range(0, 0, 0, 2), true);
    check(restore.editor.selection.isBackwards() === true, 'setup: backwards selection');
    const baseSel = selectionSnapshot(restore.editor);
    restore.editor.beginCommandPreview();
    check(restore.editor.previewCommand('touppercase') === true, 'preview on backwards selection');
    check(restore.session.getValue() === 'AB', 'preview visible');
    restore.session.setScrollTop(999); // speculative side effect (commands promise text/selection only)
    restore.editor.finishCommandPreview(false);
    check(restore.session.getValue() === 'ab', 'text restored');
    check(restore.session.getScrollTop() === 42, 'session scroll restored');
    check(restore.renderer.scrollTop === 77, 'renderer scroll restored');
    check(restore.editor.selection.isBackwards() === true, 'selection direction restored');
    check(JSON.stringify(selectionSnapshot(restore.editor)) === JSON.stringify(baseSel),
        'full oriented selection JSON restored');
    destroyContext(restore);

    // Ordinary editing while preview is open cancels first and then applies to
    // the restored base state.
    const typing = createEditor('ab');
    selectWholeLine(typing);
    typing.editor.beginCommandPreview();
    typing.editor.previewCommand('touppercase');
    check(typing.session.getValue() === 'AB', 'preview showing before external edit');
    typing.editor.insert('z');
    check(typing.session.getValue() === 'z', 'external insert acted on restored selection (ab replaced)');
    check(typing.editor.$commandPreview === null, 'preview cancelled by external edit');
    typing.undoManager.undo();
    check(typing.session.getValue() === 'ab', 'the external insert is a normal undo step');
    destroyContext(typing);

    // CommandManager-dispatched editing cancels the preview through the same
    // path as keyboard shortcuts / palette commands.
    const cmdEdit = createEditor('ab');
    selectWholeLine(cmdEdit);
    cmdEdit.editor.beginCommandPreview();
    cmdEdit.editor.previewCommand('touppercase');
    check(cmdEdit.editor.execCommand('insertstring', 'q') === true, 'external command runs');
    check(cmdEdit.session.getValue() === 'q', 'command applied after preview rollback');
    check(cmdEdit.editor.$commandPreview === null, 'CM exec cancelled preview');
    destroyContext(cmdEdit);

    // Direct UndoManager.undo while preview open cancels then undoes the
    // original history branch.
    const undoCtx = createEditor('ab');
    undoCtx.editor.selection.moveCursorTo(0, 2);
    undoCtx.editor.clearSelection();
    undoCtx.editor.execCommand('insertstring', 'x');
    undoCtx.session.markUndoGroup();
    undoCtx.editor.execCommand('insertstring', 'y');
    undoCtx.session.markUndoGroup();
    undoCtx.undoManager.undo();
    check(undoCtx.session.getValue() === 'abx', 'setup: last edit undone');
    undoCtx.editor.selection.setSelectionRange(new Range(0, 0, 0, 2)); // select 'ab', leave x
    undoCtx.editor.beginCommandPreview();
    undoCtx.editor.previewCommand('touppercase');
    check(undoCtx.session.getValue() === 'ABx', 'preview over ab portion');
    undoCtx.undoManager.undo(undoCtx.session);
    check(undoCtx.session.getValue() === 'ab', 'direct undo cancelled preview and undid x');
    check(undoCtx.undoManager.canRedo() === true, 'redo remains for the undone x');
    destroyContext(undoCtx);

    // Direct UndoManager.redo while preview open cancels then redoes.
    const redoCtx = createEditor('ab');
    redoCtx.editor.selection.moveCursorTo(0, 2);
    redoCtx.editor.clearSelection();
    redoCtx.editor.execCommand('insertstring', 'x');
    redoCtx.session.markUndoGroup();
    redoCtx.undoManager.undo();
    check(redoCtx.session.getValue() === 'ab' && redoCtx.undoManager.canRedo(), 'setup redo x');
    selectWholeLine(redoCtx);
    redoCtx.editor.beginCommandPreview();
    redoCtx.editor.previewCommand('tolowercase');
    redoCtx.undoManager.redo(redoCtx.session);
    check(redoCtx.session.getValue() === 'abx', 'direct redo cancelled preview and reapplied x');
    destroyContext(redoCtx);

    // Composition start cancels the preview and leaves normal input intact.
    const comp = createEditor('ab');
    selectWholeLine(comp);
    comp.editor.beginCommandPreview();
    comp.editor.previewCommand('touppercase');
    check(comp.session.getValue() === 'AB', 'preview before composition');
    comp.editor.onCompositionStart({});
    check(comp.session.getValue() === 'ab', 'composition start restores base');
    check(comp.editor.$commandPreview === null, 'preview cancelled on composition start');
    check(typeof comp.editor.textInput.onCompositionEnd === 'function', 'editor input pipeline intact');
    destroyContext(comp);

    // Switching sessions restores the old document and never touches the new
    // session; the new editor/session can run its own preview.
    const switching = createEditor('ab');
    selectWholeLine(switching);
    switching.editor.beginCommandPreview();
    switching.editor.previewCommand('touppercase');
    check(switching.session.getValue() === 'AB', 'old session previewed');
    const newSession = new EditSession('cd');
    const newUndo = new UndoManager();
    newSession.setUndoManager(newUndo);
    switching.editor.setSession(newSession);
    check(switching.editor.session === newSession, 'editor now uses the new session');
    check(switching.doc.getValue() === 'ab', 'old document restored by cancel-on-switch');
    check(newSession.getValue() === 'cd', 'new session document untouched');
    check(newUndo.$undoStack.length === 0, 'new session history untouched');
    check(switching.editor.$commandPreview === null, 'preview cleared by session switch');
    check(switching.editor.beginCommandPreview() === true, 'preview works on the new session');
    check(switching.editor.previewCommand('touppercase') === true, 'preview on new session');
    check(newSession.getValue() === 'CD', 'new session previews independently');
    check(switching.editor.finishCommandPreview(false) === true, 'new session preview cancels');
    check(newSession.getValue() === 'cd', 'new session restored');
    switching.editor.destroy();

    // ---- Prompt panel integration with the real src/ext/prompt.js ----------

    // Open the commands panel, move between candidates with the keyboard,
    // the live editor follows; Enter commits through the CommandManager.
    const panel = createEditor('ab');
    selectWholeLine(panel);
    panel.editor.commands.toggleRecording(panel.editor);
    const cmdLine = openCommandsPanel(panel.editor);
    check(!!panel.editor.cmdLine && typeof cmdLine.commands.exec === 'function', 'commands panel opened');
    check(!!panel.editor.$commandPreview, 'panel opened a preview session');

    check(sweepPanelTo(cmdLine, panel.editor, 'touppercase') === true,
        'keyboard navigation reaches To uppercase candidate');
    check(panel.session.getValue() === 'AB', 'editor shows uppercase preview while moving candidates');
    check(panel.editor.commands.macro.length === 0, 'navigation previews recorded no macro entries');

    pressPanelCommand(cmdLine, 'accept'); // Enter
    check(panel.session.getValue() === 'AB', 'Enter confirms uppercase result');
    check(panel.editor.$commandPreview === null, 'panel Enter closed the preview session');
    check(panel.undoManager.$undoStack.length === 1, 'confirmed panel command is one undo step');
    check(panel.editor.commands.macro.length === 1 && panel.editor.commands.macro[0][0].name === 'touppercase',
        'panel confirmation recorded exactly one macro command');
    panel.undoManager.undo();
    check(panel.session.getValue() === 'ab', 'panel commit undoes in one step');
    panel.editor.commands.toggleRecording(panel.editor);
    destroyContext(panel);

    // Esc in the panel discards the preview and leaves the original text and
    // history/macro untouched.
    const cancelPanel = createEditor('Ab');
    selectWholeLine(cancelPanel);
    cancelPanel.editor.commands.toggleRecording(cancelPanel.editor);
    const cancelCmdLine = openCommandsPanel(cancelPanel.editor);
    check(sweepPanelTo(cancelCmdLine, cancelPanel.editor, 'tolowercase') === true,
        'navigation reaches To lowercase');
    check(cancelPanel.session.getValue() === 'ab', 'lowercase preview visible');
    const escCommand = findEscCommand(cancelCmdLine);
    check(!!escCommand, 'Esc binding found on the panel input');
    pressPanelCommand(cancelCmdLine, escCommand);
    check(cancelPanel.session.getValue() === 'Ab', 'Esc restores original mixed-case text');
    check(cancelPanel.editor.$commandPreview === null, 'Esc ends the preview');
    check(cancelPanel.editor.commands.macro.length === 0, 'Esc records no macro entry');
    check(bodyOverlayCount() === 0, 'panel overlay removed after Esc');
    cancelPanel.editor.commands.toggleRecording(cancelPanel.editor);
    destroyContext(cancelPanel);

    // Starting IME composition inside the panel input while a candidate is
    // highlighted must not let the panel Enter handler confirm: Ace's command
    // key listener ignores keys during composition. After composition ends,
    // Enter works normally.
    const imePanel = createEditor('ab');
    selectWholeLine(imePanel);
    const imeCmdLine = openCommandsPanel(imePanel.editor);
    check(sweepPanelTo(imeCmdLine, imePanel.editor, 'touppercase') === true, 'candidate highlighted');
    check(imePanel.session.getValue() === 'AB', 'preview active before composition Enter');
    const panelTextarea = imeCmdLine.textInput.getElement();
    imeCmdLine.textInput.inComposition = {};
    dispatchKeyEvent(panelTextarea, 13); // Enter during composition
    check(!!imePanel.editor.$commandPreview, 'composition Enter did not finish the preview');
    check(imePanel.session.getValue() === 'AB', 'composition Enter did not confirm the candidate');
    imeCmdLine.textInput.inComposition = false;
    dispatchKeyEvent(panelTextarea, 13); // Enter after composition
    check(imePanel.session.getValue() === 'AB', 'post-composition Enter confirms');
    check(imePanel.editor.$commandPreview === null, 'post-composition Enter closed preview');
    destroyContext(imePanel);

    // An external session switch while the panel is open cancels the preview
    // and closes the panel via the preview-end lifecycle hook.
    const switchPanel = createEditor('ab');
    selectWholeLine(switchPanel);
    const switchCmdLine = openCommandsPanel(switchPanel.editor);
    check(sweepPanelTo(switchCmdLine, switchPanel.editor, 'touppercase') === true, 'candidate previewed');
    check(switchPanel.session.getValue() === 'AB', 'preview showing before switch');
    const otherSession = new EditSession('zz');
    otherSession.setUndoManager(new UndoManager());
    switchPanel.editor.setSession(otherSession);
    check(switchPanel.editor.session.getValue() === 'zz', 'new session is active and unchanged');
    check(switchPanel.doc.getValue() === 'ab', 'old session restored by switch cancellation');
    check(bodyOverlayCount() === 0, 'panel closed itself after external session switch');
    destroyContext(switchPanel);
});

// Let Ace's one-shot background timers (bracket highlights, operation reset
// timers, mock requestAnimationFrame flushes) drain before the runner exits.
setTimeout(function () {
    process.exit(process.exitCode || 0);
}, 250);
