/*
 * demo/app.js — toolbar wiring for demo/composition-format.html.
 *
 * The toolbar follows the exact integration pattern the task requires:
 *   - pointerdown (and mousedown for older engines) is prevented so the
 *     editor keeps focus while the IME candidate window is open;
 *   - button state is read with editor.hasFormat('B'|'I') with NO range,
 *     which Squire overlays with staged composition intents;
 *   - clicks call the existing editor.bold/italic/removeBold/removeItalic
 *     commands (also reachable via editor.changeFormat with no range).
 *
 * A "simulate IME" button drives the real composition events and DOM
 * rewrites for reviewers who do not have a Chinese IME installed.
 */

( function () {
    'use strict';

    var editorEl = document.getElementById( 'editor' );
    var logEl = document.getElementById( 'log' );
    var htmlOut = document.getElementById( 'html-output' );
    var selOut = document.getElementById( 'selection-output' );
    var statusEl = document.getElementById( 'comp-status' );

    var editor = new window.Squire( editorEl );
    // Expose for manual console experimentation: window.demoEditor.
    window.demoEditor = editor;

    editor.setHTML(
        '<div>甲<b>旧</b>乙</div>' +
        '<div>第二段：<i>斜体</i>与' +
        '<a href="https://example.com" target="_blank">链接文字</a>示例</div>'
    );

    var buttons = {
        B: document.getElementById( 'btn-bold' ),
        I: document.getElementById( 'btn-italic' )
    };
    var undoBtn = document.getElementById( 'btn-undo' );
    var redoBtn = document.getElementById( 'btn-redo' );
    var simulateBtn = document.getElementById( 'btn-simulate' );
    var clearLogBtn = document.getElementById( 'btn-clear-log' );
    var toggleHtmlBtn = document.getElementById( 'btn-toggle-html' );
    var htmlPanel = document.getElementById( 'html-panel' );

    function refreshButtons () {
        // No range argument: during composition Squire returns the state
        // overlaid with the staged intent, so consecutive clicks toggle
        // correctly even though the candidate DOM is not formatted yet.
        var boldActive = !!editor.hasFormat( 'B' );
        var italicActive = !!editor.hasFormat( 'I' );
        buttons.B.classList.toggle( 'active', boldActive );
        buttons.I.classList.toggle( 'active', italicActive );
        buttons.B.setAttribute( 'aria-pressed', String( boldActive ) );
        buttons.I.setAttribute( 'aria-pressed', String( italicActive ) );
    }

    function wireFormatButton ( tag, addMethod, removeMethod ) {
        var btn = buttons[ tag ];
        // Prevent the toolbar press from moving focus / cancelling the IME.
        btn.addEventListener( 'pointerdown', function ( event ) {
            event.preventDefault();
        } );
        btn.addEventListener( 'mousedown', function ( event ) {
            event.preventDefault();
        } );
        btn.addEventListener( 'click', function () {
            if ( editor.hasFormat( tag ) ) {
                editor[ removeMethod ]();
            } else {
                editor[ addMethod ]();
            }
            refreshButtons();
            updateReadouts();
        } );
    }

    wireFormatButton( 'B', 'bold', 'removeBold' );
    wireFormatButton( 'I', 'italic', 'removeItalic' );

    undoBtn.addEventListener( 'click', function () {
        editor.undo();
        refreshButtons();
        updateReadouts();
    } );
    redoBtn.addEventListener( 'click', function () {
        editor.redo();
        refreshButtons();
        updateReadouts();
    } );

    toggleHtmlBtn.addEventListener( 'click', function () {
        var hidden = htmlPanel.hasAttribute( 'hidden' );
        if ( hidden ) {
            htmlPanel.removeAttribute( 'hidden' );
            updateReadouts();
        } else {
            htmlPanel.setAttribute( 'hidden', '' );
        }
    } );

    clearLogBtn.addEventListener( 'click', function () {
        logEl.innerHTML = '';
    } );

    function addLog ( message, kind ) {
        var row = document.createElement( 'div' );
        row.className = 'log-row' + ( kind ? ' log-' + kind : '' );
        var time = new Date().toLocaleTimeString();
        var timeEl = document.createElement( 'span' );
        timeEl.className = 'log-time';
        timeEl.textContent = time;
        var msgEl = document.createElement( 'span' );
        msgEl.className = 'log-msg';
        msgEl.textContent = message;
        row.appendChild( timeEl );
        row.appendChild( msgEl );
        logEl.appendChild( row );
        while ( logEl.childNodes.length > 50 ) {
            logEl.removeChild( logEl.firstChild );
        }
        logEl.scrollTop = logEl.scrollHeight;
    }

    function updateReadouts () {
        htmlOut.textContent = editor.getHTML();
        var selected = editor.getSelectedText();
        selOut.textContent = selected ? JSON.stringify( selected ) : '(collapsed caret)';
    }

    editor.addEventListener( 'compositionformat', function ( event ) {
        var applied = !!( event && event.applied );
        statusEl.textContent = 'compositionformat applied=' + applied;
        statusEl.className = 'comp-status ' + ( applied ? 'is-applied' : 'is-empty' );
        addLog( 'compositionformat 事件：applied=' + applied +
            ( applied ? '（延迟的 B/I 意图已作为一次历史操作应用）' :
                '（无实际格式变化，未增加历史步）' ), applied ? 'ok' : 'muted' );
        refreshButtons();
        updateReadouts();
    } );

    editor.addEventListener( 'input', function () {
        updateReadouts();
    } );
    editor.addEventListener( 'pathChange', refreshButtons );
    editor.addEventListener( 'select', refreshButtons );
    editor.addEventListener( 'cursor', refreshButtons );
    editor.addEventListener( 'undoStateChange', function ( state ) {
        undoBtn.disabled = !state.canUndo;
        redoBtn.disabled = !state.canRedo;
    } );

    // ---- Scripted IME simulation (no real IME required) -----------------

    function wait ( ms ) {
        return new Promise( function ( resolve ) {
            setTimeout( resolve, ms );
        } );
    }

    function nextFrame () {
        return new Promise( function ( resolve ) {
            setTimeout( resolve, 0 );
        } );
    }

    async function runSimulation () {
        simulateBtn.disabled = true;
        addLog( '开始模拟：重置为 <div>甲<b>旧</b>乙</div> 并选中“旧”', 'muted' );
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await nextFrame();

            var root = editor.getRoot();
            var oldText = root.querySelector( 'b' ).firstChild;
            var range = document.createRange();
            range.setStart( oldText, 0 );
            range.setEnd( oldText, 1 );
            editor.setSelection( range );
            editor.focus();
            await nextFrame();
            refreshButtons();

            root.dispatchEvent( new CompositionEvent( 'compositionstart', {
                bubbles: true, data: ''
            } ) );
            addLog( 'compositionstart：候选开始（选区为“旧”）', 'muted' );

            // Candidate "zh": browser rewrites the candidate text node.
            oldText.data = 'zh';
            root.dispatchEvent( new InputEvent( 'input', {
                bubbles: true, isComposing: true, data: 'zh'
            } ) );
            await wait( 150 );

            // User clicks Bold-off then Italic while the candidate is live.
            editor.removeBold();
            refreshButtons();
            addLog( '组合中点击加粗按钮（当前为粗体 → removeBold 暂存 B=remove）；' +
                'hasFormat(B)=' + editor.hasFormat( 'B' ), 'cmd' );
            await wait( 150 );

            editor.italic();
            refreshButtons();
            addLog( '组合中点击斜体按钮（italic 暂存 I=add）；' +
                'hasFormat(I)=' + editor.hasFormat( 'I' ), 'cmd' );
            await wait( 150 );

            // Candidate evolves to the final word "中文".
            oldText.data = '中文';
            root.dispatchEvent( new InputEvent( 'input', {
                bubbles: true, isComposing: true, data: '中文'
            } ) );
            addLog( '候选更新为“中文”（DOM 被浏览器反复改写）', 'muted' );
            await wait( 150 );

            // Tail order demonstrated here: compositionend then final input.
            root.dispatchEvent( new CompositionEvent( 'compositionend', {
                bubbles: true, data: '中文'
            } ) );
            root.dispatchEvent( new InputEvent( 'input', {
                bubbles: true, isComposing: false, data: '中文'
            } ) );
            addLog( '已派发 compositionend 与最终 input，等待 MutationObserver 排空后结算…', 'muted' );
        } catch ( error ) {
            addLog( '模拟出错：' + ( error && error.message ? error.message : error ), 'error' );
        } finally {
            setTimeout( function () {
                simulateBtn.disabled = false;
            }, 400 );
        }
    }

    simulateBtn.addEventListener( 'click', runSimulation );

    refreshButtons();
    updateReadouts();
    undoBtn.disabled = true;
    redoBtn.disabled = true;
    addLog( '就绪：可用真实中文输入法在编辑框内操作 B/I 工具栏，或点击“运行脚本化 IME 流程”。', 'ok' );
}() );
