/*
 * task-contract.cjs — Composition-deferred B/I intents for Squire.
 *
 * Loads the REAL Squire source files into a bundled jsdom window (the same
 * concatenation the task support baseline uses), drives real DOM nodes and
 * real CompositionEvent/InputEvent/MutationObserver behaviour, and asserts
 * on the real editor, DOM, selection and undo history.
 *
 * Exported shape required by task_support/target.cjs:
 *   module.exports = async function ({ run }) { await run(name, check => {...}) }
 */

'use strict';

const fs = require( 'node:fs' );
const path = require( 'node:path' );
const { JSDOM } = require( path.join(
    __dirname, '..', 'task_support', 'runtime', 'node_modules', 'jsdom' ) );

const SOURCE_DIR = path.join( __dirname, '..', 'source' );
const SOURCE_FILES = [
    'intro', 'Constants', 'TreeWalker', 'Node', 'Range', 'KeyHandlers',
    'Clean', 'Clipboard', 'Editor', 'exports', 'outro'
];

function loadSquire ( dom ) {
    const win = dom.window;
    const code = SOURCE_FILES.map( function ( name ) {
        return fs.readFileSync( path.join( SOURCE_DIR, name + '.js' ), 'utf8' );
    } ).join( '\n' );
    win.eval( code );
    if ( typeof win.Squire !== 'function' ) {
        throw new Error( 'Real Squire did not load into jsdom window' );
    }
    return win.Squire;
}

function makeEnvironment ( editorCount ) {
    const dom = new JSDOM(
        '<!doctype html><html><head></head><body></body></html>',
        { pretendToBeVisual: true, runScripts: 'outside-only' } );
    const win = dom.window;
    const body = win.document.body;
    const roots = [];
    const count = editorCount || 1;
    for ( let i = 0; i < count; i += 1 ) {
        const root = win.document.createElement( 'div' );
        root.className = 'task-editor';
        body.appendChild( root );
        roots.push( root );
    }
    const Squire = loadSquire( dom );
    const editors = roots.map( function ( root ) {
        return new Squire( root );
    } );
    return {
        dom: dom,
        win: win,
        doc: win.document,
        body: body,
        roots: roots,
        root: roots[0],
        editor: editors[0],
        editors: editors,
        Squire: Squire
    };
}

function tick ( win, ms ) {
    return new Promise( function ( resolve ) {
        win.setTimeout( resolve, ms || 0 );
    } );
}

async function drain ( win, times ) {
    for ( let i = 0; i < ( times || 2 ); i += 1 ) {
        await tick( win );
    }
}

function selectNode ( win, editor, node, start, end ) {
    const range = win.document.createRange();
    range.setStart( node, start );
    range.setEnd( node, end === undefined || end === null ? start : end );
    editor.setSelection( range );
    return range;
}

function compStart ( win, root ) {
    root.dispatchEvent( new win.CompositionEvent( 'compositionstart', {
        bubbles: true, data: ''
    } ) );
}

function compEnd ( win, root, data ) {
    root.dispatchEvent( new win.CompositionEvent( 'compositionend', {
        bubbles: true, data: data
    } ) );
}

function compInput ( win, root, data, composing ) {
    root.dispatchEvent( new win.InputEvent( 'input', {
        bubbles: true,
        isComposing: composing !== false,
        data: data || ''
    } ) );
}

function waitForFormatEvent ( editor, timeoutMs ) {
    return new Promise( function ( resolve, reject ) {
        const timer = setTimeout( function () {
            reject( new Error( 'Timed out waiting for compositionformat' ) );
        }, timeoutMs || 2000 );
        editor.addEventListener( 'compositionformat', function ( event ) {
            clearTimeout( timer );
            resolve( event );
        } );
    } );
}

function recordFormatEvents ( editor ) {
    const events = [];
    editor.addEventListener( 'compositionformat', function ( event ) {
        events.push( event );
    } );
    return events;
}

function recordInputEvents ( editor ) {
    const events = [];
    editor.addEventListener( 'input', function () {
        events.push( Date.now() );
    } );
    return events;
}

function caught ( fn ) {
    try {
        fn();
        return null;
    } catch ( error ) {
        return error;
    }
}

function textNode ( root, selector ) {
    const el = root.querySelector( selector );
    if ( !el ) {
        return null;
    }
    return el.firstChild && el.firstChild.nodeType === 3 ? el.firstChild : null;
}

module.exports = async function ( contract ) {
    const run = contract.run;

    // ------------------------------------------------------------------
    // 1. The mandated example: <div>甲<b>旧</b>乙</div>, select 旧,
    //    candidates zh -> 中文; removeBold then italic during composition;
    //    final word is italic-only; undo/redo history as specified.
    // ------------------------------------------------------------------
    await run( 'headline-example-removeBold-then-italic', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const oldText = textNode( root, 'b' );
            check( !!oldText && oldText.data === '旧', 'setup: original bold text node is 旧' );

            editor.focus();
            await drain( win, 1 );
            selectNode( win, editor, oldText, 0, 1 );
            check( editor.hasFormat( 'B' ) === true,
                'pre-composition hasFormat(B) sees inherited bold' );

            const formatEvents = recordFormatEvents( editor );
            const inputEvents = recordInputEvents( editor );

            compStart( win, root );
            check( !!editor._composition && editor._composition.intents.B === null,
                'compositionstart opens a per-instance session' );

            // Candidate 1: "zh" rewrites the bold text node in place.
            oldText.data = 'zh';
            compInput( win, root, 'zh', true );
            await drain( win, 1 );
            check( inputEvents.length >= 1,
                'candidate mutations still raise the normal editor input notification' );

            // Toolbar sequence while the candidate is still being rewritten.
            editor.removeBold();
            check( root.querySelector( 'b' ).textContent === 'zh',
                'staged removeBold does not mutate the candidate DOM' );
            check( root.querySelectorAll( 'input[id^="squire-selection"]' ).length === 0,
                'staged command inserts no selection bookmark' );
            check( editor.hasFormat( 'B' ) === false,
                'hasFormat(B) overlays staged remove intent for consecutive toggles' );
            check( editor.hasFormat( 'I' ) === false,
                'untouched I format still reads the DOM (no italic yet)' );

            editor.italic();
            check( editor.hasFormat( 'I' ) === true,
                'hasFormat(I) overlays staged add intent' );
            check( editor.hasFormat( 'B' ) === false,
                'B overlay stays remove after the I command' );
            check( root.innerHTML.indexOf( '<i' ) === -1 &&
                   root.querySelector( 'b' ).textContent === 'zh',
                'staged italic inserts no <i> and leaves candidate DOM untouched' );
            check( win.getSelection().anchorNode === oldText,
                'staged commands do not move the live selection' );

            // Candidate 2: "中文" replaces "zh".
            oldText.data = '中文';
            compInput( win, root, '中文', true );
            await drain( win, 1 );

            // Tail order A: compositionend then the final non-composing input.
            const formatPromise = waitForFormatEvent( editor );
            compEnd( win, root, '中文' );
            compInput( win, root, '中文', false );
            const formatEvent = await formatPromise;
            await drain( win, 2 );

            check( formatEvent && formatEvent.applied === true,
                'compositionformat fires once with applied=true' );
            check( formatEvents.length === 1,
                'exactly one compositionformat notification per session' );
            check( editor._composition === null,
                'session is cleared after settlement' );

            const italicEl = root.querySelector( 'i' );
            check( !!italicEl && italicEl.textContent === '中文',
                'committed word 中文 is wrapped in <i>' );
            check( root.querySelector( 'b' ) === null,
                'the original <b> does not pass bold to the final word' );
            check( root.textContent.indexOf( '甲' ) === 0 &&
                   root.textContent.lastIndexOf( '乙' ) === root.textContent.length - 1,
                'surrounding 甲 and 乙 text remains in place' );
            check( editor.getSelection().toString() === '中文',
                'selection after settlement covers exactly the committed word' );

            // The deferred adjustment is a single history operation.
            editor.undo();
            await drain( win, 1 );
            const boldAfterUndo = root.querySelector( 'b' );
            check( !!boldAfterUndo && boldAfterUndo.textContent === '中文',
                'first undo restores the bold inherited by the committed word' );
            check( root.querySelector( 'i' ) === null,
                'first undo removes the deferred italic' );
            check( root.textContent.indexOf( '中文' ) !== -1,
                'undo keeps the committed text 中文' );

            editor.redo();
            await drain( win, 1 );
            check( root.querySelector( 'i' ) &&
                   root.querySelector( 'i' ).textContent === '中文' &&
                   root.querySelector( 'b' ) === null,
                'redo restores the italic-only result' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 2. Collapsed insertion point inside a plain paragraph text node.
    // ------------------------------------------------------------------
    await run( 'collapsed-caret-insertion', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲乙</div>' );
            await drain( win );
            const text = root.firstChild.firstChild;
            check( !!text && text.data === '甲乙', 'setup: plain text 甲乙' );
            selectNode( win, editor, text, 1, 1 ); // collapsed between 甲 and 乙

            compStart( win, root );
            // Browser rewrites the same text node with the candidate inserted.
            text.data = '甲zh乙';
            compInput( win, root, 'zh', true );
            await drain( win, 1 );
            editor.italic();
            check( editor.hasFormat( 'I' ) === true, 'overlay I=add for collapsed caret' );

            text.data = '甲中文乙';
            compInput( win, root, '中文', true );
            await drain( win, 1 );
            const formatPromise = waitForFormatEvent( editor );
            compEnd( win, root, '中文' );
            const event = await formatPromise;
            await drain( win, 2 );

            check( event.applied === true, 'collapsed session applies the intent' );
            const italicEl = root.querySelector( 'i' );
            check( !!italicEl && italicEl.textContent === '中文',
                'only the inserted word 中文 is italicised' );
            check( italicEl.previousSibling &&
                   italicEl.previousSibling.nodeType === 3 &&
                   italicEl.previousSibling.data === '甲',
                'the original preceding character 甲 is outside the format' );
            check( italicEl.nextSibling &&
                   italicEl.nextSibling.nodeType === 3 &&
                   italicEl.nextSibling.data === '乙',
                'the original following character 乙 is outside the format' );
            check( editor.getSelection().toString() === '中文',
                'resolved range is the word, not the final collapsed caret' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 3. Composition start selection spans b, i and a text; candidate
    //    replacement restructures the region; an out-of-range link keeps
    //    identity, attributes and listeners.
    // ------------------------------------------------------------------
    await run( 'cross-style-selection-b-i-a', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML(
                '<div>甲<b>粗</b><i>斜</i>' +
                '<a href="https://inner.example/" id="inner-link">链</a>' +
                '乙<a href="https://outside.example/" id="outside-link" target="_blank">外</a></div>' );
            await drain( win );
            const bText = root.querySelector( 'b' ).firstChild;
            const iText = root.querySelector( 'i' ).firstChild;
            const innerText = root.querySelector( '#inner-link' ).firstChild;
            const outsideLink = root.querySelector( '#outside-link' );
            let outsideClicks = 0;
            outsideLink.addEventListener( 'click', function () {
                outsideClicks += 1;
            } );

            const range = win.document.createRange();
            range.setStart( bText, 0 );
            range.setEnd( innerText, 1 );
            editor.setSelection( range );
            check( editor.getSelectedText() === '粗斜链',
                'setup: selection spans b/i/a text 粗斜链' );

            compStart( win, root );
            // Simulate the browser replacing the cross-style selection with
            // a single candidate text node at the region start.
            root.querySelector( 'b' ).removeChild( bText );
            root.querySelector( 'i' ).removeChild( iText );
            root.querySelector( '#inner-link' ).removeChild( innerText );
            const candidate = win.document.createTextNode( 'zh' );
            root.firstChild.insertBefore( candidate, root.querySelector( 'b' ) );
            compInput( win, root, 'zh', true );
            await drain( win, 1 );

            editor.removeBold();
            editor.italic();
            check( editor.hasFormat( 'B' ) === false &&
                   editor.hasFormat( 'I' ) === true,
                'overlay intents staged across cross-style session' );

            candidate.data = '中文';
            compInput( win, root, '中文', true );
            await drain( win, 1 );
            const formatPromise = waitForFormatEvent( editor );
            compEnd( win, root, '中文' );
            compInput( win, root, '中文', false );
            const event = await formatPromise;
            await drain( win, 2 );

            check( event.applied === true, 'cross-style session applies' );
            const wordItalic = root.querySelector( 'i' );
            check( !!wordItalic && wordItalic.textContent === '中文',
                'replaced word 中文 receives the staged italic' );
            check( root.querySelector( 'b' ) === null ||
                   root.querySelectorAll( 'i' )[0].textContent === '中文',
                'no bold reaches the final word' );
            check( root.querySelector( '#outside-link' ) === outsideLink,
                'out-of-range link element identity is preserved' );
            check( outsideLink.getAttribute( 'href' ) === 'https://outside.example/' &&
                   outsideLink.getAttribute( 'target' ) === '_blank',
                'out-of-range link attributes are preserved' );
            outsideLink.dispatchEvent( new win.MouseEvent( 'click', { bubbles: true } ) );
            check( outsideClicks === 1,
                'out-of-range link listener still fires' );
            check( root.textContent.indexOf( '甲' ) !== -1 &&
                   root.textContent.indexOf( '乙' ) !== -1 &&
                   root.textContent.indexOf( '外' ) !== -1,
                'surrounding original text survives' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 4. Candidate text node is split into two nodes at commit time.
    // ------------------------------------------------------------------
    await run( 'candidate-node-split-at-commit', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            selectNode( win, editor, bText, 0, 1 );
            compStart( win, root );

            bText.data = '中文';
            compInput( win, root, '中文', true );
            await drain( win, 1 );
            editor.italic();

            // Browser splits the candidate into two adjacent text nodes.
            const second = bText.splitText( 1 ); // bText="中", second="文"
            compInput( win, root, '中文', true );
            await drain( win, 1 );

            const formatPromise = waitForFormatEvent( editor );
            compEnd( win, root, '中文' );
            const event = await formatPromise;
            await drain( win, 2 );

            check( event.applied === true, 'split-candidate session applies' );
            const italicEls = root.querySelectorAll( 'i' );
            check( italicEls.length === 1 && italicEls[0].textContent === '中文',
                'both split candidate pieces are resolved and wrapped as one italic word' );
            const boldKept = root.querySelector( 'b' );
            check( !!boldKept && boldKept.textContent === '中文' &&
                   !!boldKept.querySelector( 'i' ),
                'without a removeBold intent the inherited <b> is preserved and nests the italic' );
            check( root.textContent.indexOf( '甲中文乙' ) !== -1,
                'text content across split nodes is complete' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 5. Candidate nodes split and then merge back before commit.
    // ------------------------------------------------------------------
    await run( 'candidate-node-split-then-merge', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            selectNode( win, editor, bText, 0, 1 );
            compStart( win, root );

            bText.data = 'zh';
            compInput( win, root, 'zh', true );
            await drain( win, 1 );
            editor.removeBold();
            editor.italic();

            bText.data = '中';
            const piece = bText.splitText( 1 ); // second piece is empty here? no: "中".split at 1 -> ""
            // Build a real two-piece candidate then merge it again.
            piece.data = '文';
            compInput( win, root, '中文', true );
            await drain( win, 1 );

            bText.appendData( piece.data ); // merge: bText="中文"
            piece.parentNode.removeChild( piece );
            compInput( win, root, '中文', true );
            await drain( win, 1 );

            const formatPromise = waitForFormatEvent( editor );
            compEnd( win, root, '中文' );
            compInput( win, root, '中文', false );
            const event = await formatPromise;
            await drain( win, 2 );

            check( event.applied === true, 'split-then-merge session applies' );
            const italicEl = root.querySelector( 'i' );
            check( !!italicEl && italicEl.textContent === '中文',
                'merged candidate is formatted as the single word 中文' );
            check( root.querySelector( 'b' ) === null,
                'staged removeBold took effect after node merge churn' );
            check( root.textContent.indexOf( '甲中文乙' ) !== -1,
                'no candidate text lost or duplicated by split/merge' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 6. Tail order B: final non-composing input arrives before
    //    compositionend.
    // ------------------------------------------------------------------
    await run( 'tail-order-input-before-compositionend', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            selectNode( win, editor, bText, 0, 1 );
            compStart( win, root );
            bText.data = '中文';
            compInput( win, root, '中文', true );
            await drain( win, 1 );
            editor.removeBold();
            editor.italic();
            await drain( win, 1 );

            const eventPromise = waitForFormatEvent( editor );
            compInput( win, root, '中文', false ); // final input first
            compEnd( win, root, '中文' );          // compositionend second
            const event = await eventPromise;
            await drain( win, 2 );

            check( event.applied === true, 'input-before-end order still settles' );
            const italicEl = root.querySelector( 'i' );
            check( !!italicEl && italicEl.textContent === '中文' &&
                   root.querySelector( 'b' ) === null,
                'result identical for the reversed tail event order' );
            editor.undo();
            await drain( win, 1 );
            check( root.querySelector( 'b' ) &&
                   root.querySelector( 'b' ).textContent === '中文' &&
                   root.querySelector( 'i' ) === null,
                'history still restores inherited bold for reversed order' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 7. Non-empty commit whose text equals the original selection text.
    // ------------------------------------------------------------------
    await run( 'same-text-nonempty-commit-applies', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            selectNode( win, editor, bText, 0, 1 );
            compStart( win, root );
            editor.removeBold();
            editor.italic();
            // Candidate cycles and finally commits the same character 旧.
            bText.data = 'zh';
            compInput( win, root, 'zh', true );
            await drain( win, 1 );
            bText.data = '旧';
            compInput( win, root, '旧', true );
            await drain( win, 1 );

            const formatPromise = waitForFormatEvent( editor );
            compEnd( win, root, '旧' );
            const event = await formatPromise;
            await drain( win, 2 );

            check( event.applied === true,
                'non-empty commit applies even when text equals the original selection' );
            const italicEl = root.querySelector( 'i' );
            check( !!italicEl && italicEl.textContent === '旧',
                'same-text commit receives the staged italic' );
            check( root.querySelector( 'b' ) === null,
                'staged removeBold is applied to the same-text word' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 8. Cancellation: empty compositionend after structure is restored.
    // ------------------------------------------------------------------
    await run( 'cancel-empty-compositionend-discards-intents', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            selectNode( win, editor, bText, 0, 1 );
            const events = recordFormatEvents( editor );
            const stackBefore = editor._undoStackLength;

            compStart( win, root );
            bText.data = 'zh';
            compInput( win, root, 'zh', true );
            await drain( win, 1 );
            editor.removeBold();
            editor.italic();
            check( editor.hasFormat( 'B' ) === false &&
                   editor.hasFormat( 'I' ) === true,
                'intents staged before cancel are observable via overlay' );

            // Browser restores the start structure on Escape.
            bText.data = '旧';
            await drain( win, 1 );
            const eventPromise = waitForFormatEvent( editor );
            compEnd( win, root, '' );
            const event = await eventPromise;
            await drain( win, 2 );

            check( event.applied === false, 'empty compositionend reports applied=false' );
            check( events.length === 1, 'cancel notifies exactly once' );
            check( root.querySelector( 'b' ) &&
                   root.querySelector( 'b' ).textContent === '旧' &&
                   root.querySelector( 'i' ) === null,
                'cancel leaves the original bold structure untouched' );
            check( editor._undoStackLength === stackBefore,
                'cancel adds no history step' );
            check( editor._composition === null, 'cancel clears the session' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 9. Consecutive toolbar toggles driven through the hasFormat overlay;
    //    toggling back to the inherited state yields applied=false and no
    //    new history step.
    // ------------------------------------------------------------------
    await run( 'consecutive-toggles-return-to-original', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            editor.focus();
            await drain( win, 1 );
            selectNode( win, editor, bText, 0, 1 );
            const stackBefore = editor._undoStackLength;

            compStart( win, root );
            bText.data = '中文';
            compInput( win, root, '中文', true );
            await drain( win, 1 );
            // A real IME keeps the live selection on the candidate; re-establish
            // a fresh range over the rewritten node (jsdom collapses cached
            // range offsets when text data is replaced wholesale).
            selectNode( win, editor, bText, 0, bText.length );

            // Exact application-side toggle pattern: query overlay state,
            // then call the matching existing command (no range).
            const boldStates = [];
            const toggleBold = function () {
                boldStates.push( editor.hasFormat( 'B' ) );
                if ( editor.hasFormat( 'B' ) ) {
                    editor.removeBold();
                } else {
                    editor.bold();
                }
            };
            const italicStates = [];
            const toggleItalic = function () {
                italicStates.push( editor.hasFormat( 'I' ) );
                if ( editor.hasFormat( 'I' ) ) {
                    editor.removeItalic();
                } else {
                    editor.italic();
                }
            };

            toggleBold();   // DOM has B -> removeBold (intent remove)
            toggleBold();   // overlay says false -> bold (intent add = original)
            toggleItalic(); // no I -> italic (intent add)
            toggleItalic(); // overlay says true -> removeItalic (intent remove = original)

            check( JSON.stringify( boldStates ) === '[true,false]',
                'bold toggle queries alternate through the overlay: ' + boldStates.join( ',' ) );
            check( JSON.stringify( italicStates ) === '[false,true]',
                'italic toggle queries alternate through the overlay: ' + italicStates.join( ',' ) );
            check( root.querySelector( 'b' ).textContent === '中文' &&
                   root.querySelector( 'i' ) === null,
                'all toggles staged only; candidate DOM unchanged' );

            const formatPromise = waitForFormatEvent( editor );
            compEnd( win, root, '中文' );
            const event = await formatPromise;
            await drain( win, 2 );

            check( event.applied === false,
                'net intents equal the inherited state -> applied=false' );
            check( root.querySelector( 'b' ) &&
                   root.querySelector( 'b' ).textContent === '中文' &&
                   root.querySelector( 'i' ) === null,
                'document remains bold-only after settling a no-op toggle cycle' );
            check( editor._undoStackLength === stackBefore,
                'toggle-back-to-original adds no undo history step' );
            check( editor.hasFormat( 'B' ) === true &&
                   editor.hasFormat( 'I' ) === false,
                'post-settlement hasFormat reads the restored DOM state' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 10. A normal format command executed synchronously inside the
    //     compositionformat handler is a separate later history step.
    // ------------------------------------------------------------------
    await run( 'reentrant-command-inside-compositionformat', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            selectNode( win, editor, bText, 0, 1 );
            compStart( win, root );
            bText.data = '中文';
            compInput( win, root, '中文', true );
            await drain( win, 1 );
            editor.removeBold();
            editor.italic();
            await drain( win, 1 );

            let handlerApplied = null;
            let reentrantUText = null;
            editor.addEventListener( 'compositionformat', function ( event ) {
                handlerApplied = event.applied;
                // Synchronous normal command after the deferred settlement.
                editor.underline();
                const u = root.querySelector( 'u' );
                reentrantUText = u ? u.textContent : null;
            } );

            compEnd( win, root, '中文' );
            compInput( win, root, '中文', false );
            await drain( win, 3 );

            check( handlerApplied === true, 'notification carried applied=true' );
            check( reentrantUText === '中文',
                'reentrant underline command executed synchronously and formatted the word' );
            const finalU = root.querySelector( 'u' );
            const finalI = root.querySelector( 'i' );
            check( !!finalU && finalU.textContent === '中文' &&
                   !!finalI && finalI.textContent === '中文',
                'final word carries both deferred italic and reentrant underline' );

            editor.undo();
            await drain( win, 1 );
            check( root.querySelector( 'u' ) === null &&
                   root.querySelector( 'i' ) &&
                   root.querySelector( 'i' ).textContent === '中文',
                'first undo removes only the reentrant underline step' );

            editor.undo();
            await drain( win, 1 );
            check( root.querySelector( 'b' ) &&
                   root.querySelector( 'b' ).textContent === '中文' &&
                   root.querySelector( 'i' ) === null &&
                   root.querySelector( 'u' ) === null,
                'second undo returns the deferred step target: inherited bold only' );

            editor.redo();
            await drain( win, 1 );
            check( root.querySelector( 'i' ) &&
                   root.querySelector( 'i' ).textContent === '中文' &&
                   root.querySelector( 'u' ) === null,
                'redo restores the deferred italic step before the reentrant underline' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 11. During composition, other formats and explicit-range calls throw
    //     before any state change; plain commands keep working afterwards.
    // ------------------------------------------------------------------
    await run( 'guard-rejects-other-formats-and-explicit-range', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            selectNode( win, editor, bText, 0, 1 );
            compStart( win, root );
            bText.data = '中文';
            await drain( win, 1 );
            const htmlBefore = root.innerHTML;
            const stackBefore = editor._undoStackLength;

            const underlineError = caught( function () { editor.underline(); } );
            check( !!underlineError, 'underline (other format) throws during composition' );
            check( root.innerHTML === htmlBefore,
                'rejected underline changed no DOM' );
            check( editor._undoStackLength === stackBefore,
                'rejected command recorded no history checkpoint' );

            const explicitRange = win.document.createRange();
            explicitRange.setStart( bText, 0 );
            explicitRange.setEnd( bText, 2 );
            const rangeError = caught( function () {
                editor.changeFormat( { tag: 'I' }, null, explicitRange );
            } );
            check( !!rangeError, 'explicit-range changeFormat throws during composition' );
            check( root.innerHTML === htmlBefore,
                'rejected explicit-range call changed no DOM' );

            const attributedError = caught( function () {
                editor.changeFormat( { tag: 'B', attributes: { class: 'x' } } );
            } );
            check( !!attributedError,
                'attribute-bearing B changeFormat is outside the plain B/I staging' );
            check( root.innerHTML === htmlBefore,
                'rejected attributed call changed no DOM' );

            // Plain staged commands still work after the rejected attempts.
            editor.italic();
            check( editor.hasFormat( 'I' ) === true,
                'plain italic staging still works after rejections' );

            const formatPromise = waitForFormatEvent( editor );
            compEnd( win, root, '中文' );
            const event = await formatPromise;
            await drain( win, 2 );
            check( event.applied === true &&
                   root.querySelector( 'i' ).textContent === '中文',
                'settlement after rejected calls applies the valid staged intent' );

            // Normal formatting capability is intact once composition ends.
            editor.underline();
            await drain( win, 1 );
            check( root.querySelector( 'u' ) &&
                   root.querySelector( 'u' ).textContent === '中文',
                'normal underline command works after composition settles' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 12. setHTML and destroy void pending sessions; late events cannot
    //     format the new content.
    // ------------------------------------------------------------------
    await run( 'sethtml-and-destroy-invalidate-pending-session', async function ( check ) {
        // 12a. setHTML invalidation.
        const envA = makeEnvironment();
        try {
            const { win, root, editor } = envA;
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            selectNode( win, editor, bText, 0, 1 );
            const events = recordFormatEvents( editor );
            compStart( win, root );
            editor.removeBold();
            editor.italic();
            check( !!editor._composition, 'session active before setHTML' );

            editor.setHTML( '<div>新的内容</div>' );
            check( editor._composition === null,
                'setHTML discards the pending composition session' );

            // Late session events must not resurrect anything.
            compEnd( win, root, '中文' );
            compInput( win, root, '中文', false );
            await drain( win, 3 );
            check( events.length === 0,
                'no compositionformat is delivered for a setHTML-voided session' );
            check( root.textContent === '新的内容' &&
                   root.querySelector( 'i' ) === null &&
                   root.querySelector( 'b' ) === null,
                'late events do not format the replacement content' );
        } finally {
            envA.editor.destroy();
            envA.dom.window.close();
        }

        // 12b. destroy invalidation and listener removal.
        const envB = makeEnvironment();
        try {
            const { win, root, editor } = envB;
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await drain( win );
            const bText = textNode( root, 'b' );
            selectNode( win, editor, bText, 0, 1 );
            const events = recordFormatEvents( editor );
            compStart( win, root );
            editor.italic();
            editor.destroy();
            check( editor._composition === null,
                'destroy discards the pending composition session' );

            compEnd( win, root, '中文' );
            compInput( win, root, '中文', false );
            await drain( win, 3 );
            check( events.length === 0,
                'destroyed editor emits no compositionformat for late events' );
            check( root.textContent.indexOf( '旧' ) !== -1 &&
                   root.querySelector( 'i' ) === null,
                'destroyed editor DOM is untouched by late composition events' );
        } finally {
            envB.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 13. Two Squire instances in one document keep separate state.
    // ------------------------------------------------------------------
    await run( 'two-instances-keep-separate-state', async function ( check ) {
        const env = makeEnvironment( 2 );
        const { win, roots, editors } = env;
        const [ rootA, rootB ] = roots;
        const [ editorA, editorB ] = editors;
        try {
            editorA.setHTML( '<div>甲<b>旧</b>乙</div>' );
            editorB.setHTML( '<div>丙<i>斜</i>丁</div>' );
            await drain( win );

            const bTextA = textNode( rootA, 'b' );
            const iTextB = rootB.querySelector( 'i' ).firstChild;
            selectNode( win, editorA, bTextA, 0, 1 );
            selectNode( win, editorB, iTextB, 0, 1 );

            const eventsA = recordFormatEvents( editorA );
            const eventsB = recordFormatEvents( editorB );

            compStart( win, rootA );
            bTextA.data = '中文A';
            await drain( win, 1 );
            editorA.removeBold();
            editorA.italic();
            const eventAPromise = waitForFormatEvent( editorA );
            compEnd( win, rootA, '中文A' );
            const eventA = await eventAPromise;
            await drain( win, 2 );

            check( eventA.applied === true && eventsA.length === 1,
                'editor A settles its own session and notifies once' );
            check( rootA.querySelector( 'i' ).textContent === '中文A' &&
                   rootA.querySelector( 'b' ) === null,
                'editor A result has only italic 中文A' );
            check( editorB._composition === null && eventsB.length === 0,
                'editor B has no session or notification from A events' );
            check( rootB.querySelector( 'i' ).textContent === '斜',
                'editor B content is untouched by A composition' );

            // Now a session in B with its own intent (bold add on the
            // already-italic word; B/I overlay state is per instance).
            // Focus B explicitly and keep a fresh selection on its
            // candidate (the two instances share one document Selection).
            editorB.focus();
            await drain( win, 1 );
            selectNode( win, editorB, iTextB, 0, 1 );
            compStart( win, rootB );
            check( editorB._composition !== editorA._composition,
                'each instance owns its session object' );
            iTextB.data = '中文B';
            await drain( win, 1 );
            selectNode( win, editorB, iTextB, 0, iTextB.length );
            editorB.bold();
            check( editorB.hasFormat( 'B' ) === true &&
                   editorB.hasFormat( 'I' ) === true,
                'editor B overlays its own bold intent on inherited italic' );
            const eventBPromise = waitForFormatEvent( editorB );
            compEnd( win, rootB, '中文B' );
            const eventB = await eventBPromise;
            await drain( win, 2 );

            check( eventB.applied === true && eventsB.length === 1,
                'editor B settles its own session independently' );
            const bInB = rootB.querySelector( 'b' );
            const iInB = rootB.querySelector( 'i' );
            check( !!bInB && bInB.textContent === '中文B' &&
                   !!iInB && iInB.textContent === '中文B',
                'editor B final word carries both bold and italic' );
            check( rootA.querySelector( 'i' ).textContent === '中文A',
                'editor A remains unaffected by B session' );
        } finally {
            editors.forEach( function ( editor ) { editor.destroy(); } );
            env.dom.window.close();
        }
    } );

    // ------------------------------------------------------------------
    // 14. A plain composition with no toolbar command still settles and
    //     notifies exactly once with applied=false and no history step.
    // ------------------------------------------------------------------
    await run( 'plain-composition-no-intents-notifies-false', async function ( check ) {
        const env = makeEnvironment();
        const { win, root, editor } = env;
        try {
            editor.setHTML( '<div>甲中乙</div>' );
            await drain( win );
            const text = root.firstChild.firstChild;
            const stackBefore = editor._undoStackLength;
            const events = recordFormatEvents( editor );

            selectNode( win, editor, text, 1, 2 ); // select 中
            compStart( win, root );
            text.data = '甲zh乙';
            compInput( win, root, 'zh', true );
            await drain( win, 1 );
            text.data = '甲中文乙';
            compInput( win, root, '中文', true );
            await drain( win, 1 );

            const formatPromise = waitForFormatEvent( editor );
            compEnd( win, root, '中文' );
            const event = await formatPromise;
            await drain( win, 2 );

            check( events.length === 1, 'plain session notifies exactly once' );
            check( event.applied === false,
                'no staged B/I intent -> applied=false' );
            check( root.querySelector( 'b' ) === null &&
                   root.querySelector( 'i' ) === null,
                'no formatting tags are added for a command-free composition' );
            check( root.textContent.indexOf( '甲中文乙' ) !== -1,
                'committed text is present' );
            check( editor._undoStackLength === stackBefore,
                'a command-free composition adds no format history step' );
        } finally {
            editor.destroy();
            env.dom.window.close();
        }
    } );
};
