/* Task contract tests for IME (composition) aware B/I formatting.
 *
 * These drive the real Squire source (as the baseline harness does) inside the
 * bundled jsdom runtime, using real DOM nodes, ranges and composition events.
 */

const fs = require( 'node:fs' );
const path = require( 'node:path' );

const { JSDOM } = require( path.join(
    __dirname, '..', 'task_support', 'runtime', 'node_modules', 'jsdom' ) );

const SOURCE_FILES = [
    'intro', 'Constants', 'TreeWalker', 'Node', 'Range', 'KeyHandlers',
    'Clean', 'Clipboard', 'Editor', 'exports', 'outro'
];

const SOURCE = SOURCE_FILES.map( function ( name ) {
    return fs.readFileSync(
        path.join( __dirname, '..', 'source', name + '.js' ), 'utf8' );
}).join( '\n' );

function createDom ( extraHtml ) {
    const dom = new JSDOM(
        '<!doctype html><div id="editor" contenteditable="true"></div>' +
        ( extraHtml || '' ), {
            pretendToBeVisual: true,
            runScripts: 'outside-only'
        });
    dom.window.eval( SOURCE );
    return dom;
}

function makeEditor ( dom, id ) {
    const win = dom.window;
    const root = win.document.querySelector( '#' + ( id || 'editor' ) );
    return {
        win: win,
        root: root,
        editor: new win.Squire( root )
    };
}

function helpers ( win, root, editor ) {
    const tick = function ( ms ) {
        return new Promise( function ( resolve ) {
            win.setTimeout( resolve, ms || 0 );
        });
    };
    // Give the settle timer, MutationObserver delivery and focus restoration a
    // chance to run.
    const settle = function () { return tick( 30 ); };

    const setWindowSelection = function ( range ) {
        const sel = win.getSelection();
        if ( sel ) {
            sel.removeAllRanges();
            sel.addRange( range );
        }
    };

    const select = function ( node, start, end ) {
        if ( end === undefined ) { end = start; }
        const range = win.document.createRange();
        range.setStart( node, start );
        range.setEnd( node, end );
        editor.setSelection( range );
        setWindowSelection( range );
        return range;
    };

    const start = function () {
        root.dispatchEvent( new win.CompositionEvent( 'compositionstart', {
            bubbles: true,
            data: ''
        }));
    };

    const input = function ( data, isComposing ) {
        root.dispatchEvent( new win.InputEvent( 'input', {
            bubbles: true,
            data: data,
            inputType: isComposing ?
                'insertCompositionText' : 'insertText',
            isComposing: isComposing === undefined ? true : isComposing
        }));
    };

    const end = function ( data ) {
        root.dispatchEvent( new win.CompositionEvent( 'compositionend', {
            bubbles: true,
            data: data
        }));
    };

    return {
        tick: tick,
        settle: settle,
        select: select,
        setWindowSelection: setWindowSelection,
        start: start,
        input: input,
        end: end
    };
}

module.exports = async function contract ( { run } ) {

    // 1. The worked example from the task: select "旧" inside <b>, candidate
    //    goes "zh" -> "中文", deferred removeBold then italic. The final word
    //    must be italic only, neighbours untouched, and excluded from the
    //    original <b>. Undo/redo must expose the deferred adjustment as one
    //    history step.
    await run( 'example bounce bold to italic', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
        });
        try {
            editor.setHTML( '<div>甲<b>旧</b>乙</div>' );
            await h.tick();
            h.select( root.querySelector( 'b' ).firstChild, 0, 1 );
            h.start();

            // Candidate "zh" typed inside the (still bold) <b>.
            root.querySelector( 'b' ).firstChild.data = 'zh';
            h.select( root.querySelector( 'b' ).firstChild, 2 );
            h.input( 'zh' );
            await h.tick();

            const candidateHtml = root.innerHTML;
            editor.removeBold();
            editor.italic();
            check( root.innerHTML === candidateHtml,
                'deferred commands do not mutate candidate DOM' );
            check( root.querySelector( '#squire-selection-start' ) === null,
                'no selection bookmark inserted while composing' );
            check( editor.hasFormat( 'B' ) === false,
                'hasFormat(B) reflects deferred removal' );
            check( editor.hasFormat( 'I' ) === true,
                'hasFormat(I) reflects deferred addition' );

            // Candidate becomes "中文"; commit.
            root.querySelector( 'b' ).firstChild.data = '中文';
            h.select( root.querySelector( 'b' ).firstChild, 2 );
            h.input( '中文' );
            await h.tick();
            h.end( '中文' );
            h.input( '中文', false );
            await h.settle();

            check( events.length === 1 && events[0] === true,
                'one compositionformat event with applied=true' );
            check( root.textContent === '甲中文乙',
                'surrounding characters unchanged' );
            check( root.querySelectorAll( 'b' ).length === 0,
                'original <b> does not carry bold into final word' );
            const italic = root.querySelector( 'i' );
            check( italic && italic.textContent === '中文',
                'final word is italic' );
            check( root.textContent === '甲中文乙' &&
                root.firstChild.firstChild.data === '甲' &&
                root.firstChild.childNodes[ 2 ].data === '乙',
                'neighbouring text nodes keep their content' );

            editor.undo();
            await h.settle();
            const undoBold = root.querySelector( 'b' );
            check( root.textContent === '甲中文乙' &&
                undoBold && undoBold.textContent === '中文' &&
                root.querySelector( 'i' ) === null,
                'undo restores inherited bold and drops italic' );

            editor.redo();
            await h.settle();
            check( root.querySelector( 'i' ) &&
                root.querySelector( 'i' ).textContent === '中文' &&
                root.querySelector( 'b' ) === null,
                'redo restores italic-only formatting' );
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 2. Compositionstart at a collapsed insertion point inside one block.
    await run( 'collapsed insertion point', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
        });
        try {
            editor.setHTML( '<div>甲中乙</div>' );
            await h.tick();
            const text = root.firstChild.firstChild;
            h.select( text, 1 );
            h.start();
            check( editor.hasFormat( 'B' ) === false &&
                editor.hasFormat( 'I' ) === false,
                'no format before any command' );

            text.data = '甲zh乙';
            h.select( text, 3 );
            h.input( 'zh' );
            await h.tick();

            editor.bold();
            check( editor.hasFormat( 'B' ) === true,
                'intent visible to hasFormat(B) before commit' );
            editor.italic();
            check( editor.hasFormat( 'I' ) === true,
                'intent visible to hasFormat(I) before commit' );
            check( root.querySelector( 'b' ) === null,
                'no bold element written during composition' );

            text.data = '甲中文乙';
            h.select( text, 3 );
            h.input( '中文' );
            await h.tick();
            h.end( '中文' );
            await h.settle();

            check( events.length === 1 && events[0] === true,
                'applied notification for collapsed composition' );
            check( root.textContent === '甲中文乙',
                'collapsed composition text preserved' );
            const bold = root.querySelector( 'b' );
            const italic = root.querySelector( 'i' );
            check( bold && bold.textContent === '中文' &&
                italic && italic.textContent === '中文',
                'both deferred formats wrap only the composed word' );
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 3. Selection at compositionstart crosses b/i/a nodes; replacing the
    //    candidate with a new word must format only the word and leave the
    //    link's identity, attributes and listeners intact.
    await run( 'cross-style selection preserves outside link', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
        });
        try {
            editor.setHTML(
                '<div>甲<b>旧</b><i>乙</i>' +
                '<a href="#keep" id="keep">丙</a>丁</div>' );
            await h.tick();
            const anchor = root.querySelector( '#keep' );
            let clicks = 0;
            const onClick = function () { clicks += 1; };
            anchor.addEventListener( 'click', onClick );
            const hrefBefore = anchor.getAttribute( 'href' );

            const bold = root.querySelector( 'b' );
            const italic = root.querySelector( 'i' );
            const range = win.document.createRange();
            range.setStart( bold.firstChild, 0 );
            range.setEnd( italic.firstChild, 1 );
            editor.setSelection( range );
            h.setWindowSelection( range );
            h.start();

            // The browser replaces the styled span with one plain candidate
            // (in this simulation the candidate reuses the bold text node).
            bold.firstChild.data = '中文';
            h.select( bold.firstChild, 2 );
            h.input( '中文' );
            await h.tick();

            editor.removeBold();
            editor.italic();
            check( editor.hasFormat( 'B' ) === false &&
                editor.hasFormat( 'I' ) === true,
                'hasFormat layers both intents after cross-style start' );

            h.end( '中文' );
            h.input( '中文', false );
            await h.settle();

            check( events.length === 1 && events[0] === true,
                'cross-style composition applied once' );
            check( root.textContent === '甲中文乙丙丁',
                'text around the replaced span preserved' );
            const wordItalic = root.querySelectorAll( 'i' );
            let covered = '';
            Array.prototype.forEach.call( wordItalic, function ( el ) {
                covered += el.textContent;
            });
            check( covered.indexOf( '中文' ) === 0 &&
                root.querySelectorAll( 'b' ).length === 0,
                'composed word italic and original bold gone' );

            const word = root.textContent.slice( 1, 3 );
            check( word === '中文',
                'composed word is exactly the committed text' );
            check( root.querySelector( '#keep' ) === anchor,
                'outside link element identity preserved' );
            check( anchor.getAttribute( 'href' ) === hrefBefore,
                'link attributes preserved' );
            anchor.dispatchEvent( new win.MouseEvent( 'click', {
                bubbles: true
            }));
            check( clicks === 1,
                'link listener preserved' );
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 4. The browser splits and merges text nodes around the candidate; the
    //    deferred format must still cover the whole final word only.
    await run( 'split and merged text nodes', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
        });
        try {
            editor.setHTML( '<div>甲中乙</div>' );
            await h.tick();
            const text = root.firstChild.firstChild;
            h.select( text, 1 );
            h.start();
            editor.italic();

            // Split "中乙" away from "甲", then split the candidate across
            // two separate text nodes ("中" and "文") before "乙".
            const middle = text.splitText( 1 );
            const tail = middle.splitText( 1 );
            middle.data = '中';
            const suffix = win.document.createTextNode( '文' );
            middle.parentNode.insertBefore( suffix, tail );
            h.select( suffix, 1 );
            h.input( '中文' );
            await h.tick();
            h.end( '中文' );
            h.input( '中文', false );
            await h.settle();

            check( events.length === 1 && events[0] === true,
                'split/merged candidate applied once' );
            check( root.textContent === '甲中文乙',
                'neighbouring split text nodes unchanged' );
            const italic = root.querySelector( 'i' );
            check( italic && italic.textContent === '中文' &&
                root.textContent === '甲中文乙',
                'italic covers the whole word' );
            const div = root.firstElementChild;
            check( div.firstChild.data === '甲',
                'character before the word untouched' );
            check( div.childNodes[ 2 ].data === '乙',
                'character after the word untouched' );
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 5. Both final-event orders: compositionend before the last non-composing
    //    input, and that input before compositionend.
    await run( 'both final event orders', async function ( check ) {
        const orders = [ 'compositionend-first', 'final-input-first' ];
        try {
            for ( let i = 0; i < orders.length; i += 1 ) {
                const order = orders[i];
                const dom = createDom();
                const win = dom.window;
                const root = win.document.querySelector( '#editor' );
                const editor = new win.Squire( root );
                const h = helpers( win, root, editor );
                const events = [];
                editor.addEventListener( 'compositionformat',
                    function ( event ) {
                        events.push( event.applied );
                    });
                try {
                    editor.setHTML( '<div>甲中乙</div>' );
                    await h.tick();
                    const text = root.firstChild.firstChild;
                    h.select( text, 1 );
                    h.start();
                    editor.bold();
                    text.data = '甲中文乙';
                    h.select( text, 3 );
                    h.input( '中文' );
                    await h.tick();
                    if ( order === 'compositionend-first' ) {
                        h.end( '中文' );
                        h.input( '中文', false );
                    } else {
                        h.input( '中文', false );
                        h.end( '中文' );
                    }
                    await h.settle();
                    const bold = root.querySelector( 'b' );
                    check( events.length === 1 && events[0] === true,
                        order + ': one applied notification' );
                    check( bold && bold.textContent === '中文' &&
                        root.textContent === '甲中文乙',
                        order + ': bold applied to final word' );
                } finally {
                    editor.destroy();
                    win.close();
                }
            }
        } catch ( error ) {
            throw error;
        }
    });

    // 6. Non-empty commit whose text equals the original selection.
    await run( 'same text commit still applies', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
        });
        try {
            editor.setHTML( '<div>甲旧乙</div>' );
            await h.tick();
            const text = root.firstChild.firstChild;
            const selection = win.document.createRange();
            selection.setStart( text, 1 );
            selection.setEnd( text, 2 );
            editor.setSelection( selection );
            h.setWindowSelection( selection );
            h.start();
            editor.bold();
            h.end( '旧' );
            await h.settle();

            check( events.length === 1 && events[0] === true,
                'identical text commit is applied' );
            const bold = root.querySelector( 'b' );
            check( bold && bold.textContent === '旧',
                'bold wraps the committed identical text' );
            check( root.textContent === '甲旧乙',
                'identical text preserved' );
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 7. Cancelled composition: empty data and restored structure discards the
    //    intent and notifies applied=false.
    await run( 'cancel discards intent', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
        });
        try {
            editor.setHTML( '<div>甲中乙</div>' );
            await h.tick();
            const text = root.firstChild.firstChild;
            h.select( text, 1 );
            h.start();
            editor.italic();

            // Candidate appears...
            text.data = '甲zh乙';
            h.select( text, 3 );
            h.input( 'zh' );
            await h.tick();
            // ...and the browser restores the original structure when cancelled.
            text.data = '甲中乙';
            h.select( text, 1 );
            await h.tick();
            h.end( '' );
            await h.settle();

            check( events.length === 1 && events[0] === false,
                'cancel notifies applied=false' );
            check( root.textContent === '甲中乙' &&
                root.querySelector( 'i' ) === null &&
                root.querySelector( 'b' ) === null,
                'cancelled intent leaves no formatting' );
            editor.undo();
            await h.settle();
            check( root.textContent === '甲中乙' &&
                root.querySelector( 'i' ) === null &&
                root.querySelector( 'b' ) === null,
                'cancel adds no formatting history step' );
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 8. Continuous toggling: layered hasFormat state and last add/remove wins.
    await run( 'continuous toggles and last command wins', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
        });
        try {
            editor.setHTML( '<div>甲中乙</div>' );
            await h.tick();
            const text = root.firstChild.firstChild;
            h.select( text, 1 );
            h.start();

            editor.bold();
            check( editor.hasFormat( 'B' ) === true,
                'button state bold after bold()' );
            editor.removeBold();
            check( editor.hasFormat( 'B' ) === false,
                'button state clears after removeBold()' );
            editor.italic();
            check( editor.hasFormat( 'I' ) === true,
                'italic intent set' );
            editor.italic();
            check( editor.hasFormat( 'I' ) === true,
                'repeating italic stays set' );

            text.data = '甲中文乙';
            h.select( text, 3 );
            h.input( '中文' );
            await h.tick();
            h.end( '中文' );
            await h.settle();

            check( events.length === 1 && events[0] === true,
                'net change from toggles applied once' );
            check( root.querySelector( 'i' ) &&
                root.querySelector( 'i' ).textContent === '中文' &&
                root.querySelector( 'b' ) === null,
                'only last-add italics applied' );

            // A separate session that returns to the original state must add
            // no formatting history. Compare its undo result with an editor
            // where no command was issued at all.
            const runSession = async function ( doCommands ) {
                const d = createDom();
                const w = d.window;
                const r = w.document.querySelector( '#editor' );
                const e = new w.Squire( r );
                const hh = helpers( w, r, e );
                try {
                    e.setHTML( '<div>甲中乙</div>' );
                    await hh.tick();
                    const t = r.firstChild.firstChild;
                    hh.select( t, 1 );
                    hh.start();
                    if ( doCommands ) {
                        e.bold();
                        e.removeBold();
                    }
                    t.data = '甲中文乙';
                    hh.select( t, 3 );
                    hh.input( '中文' );
                    await hh.tick();
                    const evs = [];
                    e.addEventListener( 'compositionformat',
                        function ( event ) { evs.push( event.applied ); });
                    hh.end( '中文' );
                    await hh.settle();
                    const after = r.textContent;
                    const afterHtml = r.innerHTML;
                    e.undo();
                    await hh.settle();
                    const undoText = r.textContent;
                    const undoHtml = r.innerHTML;
                    e.destroy();
                    w.close();
                    return { text: undoText, html: undoHtml, after: after,
                        afterHtml: afterHtml, events: evs };
                } catch ( error ) {
                    w.close();
                    throw error;
                }
            };
            const withToggles = await runSession( true );
            const without = await runSession( false );
            check( withToggles.events.length === 1 &&
                withToggles.events[0] === false,
                'return-to-original toggle notifies applied=false' );
            check( withToggles.after === without.after &&
                withToggles.afterHtml === without.afterHtml &&
                withToggles.text === without.text &&
                withToggles.html === without.html,
                'return-to-original toggle adds no history step' );
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 9. Re-entrant regular command inside the compositionformat notification
    //    is a later history step; notification fires exactly once.
    await run( 're-entrant command in notification', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
            if ( event.applied ) {
                editor.italic();
            }
        });
        try {
            editor.setHTML( '<div>甲中乙</div>' );
            await h.tick();
            const text = root.firstChild.firstChild;
            h.select( text, 1 );
            h.start();
            editor.bold();
            text.data = '甲中文乙';
            h.select( text, 3 );
            h.input( '中文' );
            await h.tick();
            h.end( '中文' );
            await h.settle();

            check( events.length === 1 && events[0] === true,
                'notification fires once despite re-entry' );
            check( root.querySelector( 'b' ) &&
                root.querySelector( 'i' ) &&
                root.querySelector( 'i' ).textContent === '中文',
                're-entrant italic applied synchronously' );

            editor.undo();
            await h.settle();
            check( root.innerHTML === '<div>甲<b>中文</b>乙<br></div>' &&
                root.querySelector( 'i' ) === null,
                'first undo removes only the re-entrant italic' );

            editor.undo();
            await h.settle();
            check( root.querySelector( 'b' ) === null &&
                root.textContent === '甲中文乙',
                'second undo removes the deferred bold alone' );

            editor.undo();
            await h.settle();
            check( root.textContent === '甲中乙',
                'third undo returns to pre-composition text' );
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 10. Two editors keep independent composition state and notifications.
    await run( 'two editors keep separate state', async function ( check ) {
        const dom = createDom(
            '<div id="editor2" contenteditable="true"></div>' );
        const win = dom.window;
        const rootA = win.document.querySelector( '#editor' );
        const rootB = win.document.querySelector( '#editor2' );
        const editorA = new win.Squire( rootA );
        const editorB = new win.Squire( rootB );
        const hA = helpers( win, rootA, editorA );
        const hB = helpers( win, rootB, editorB );
        const eventsA = [];
        const eventsB = [];
        editorA.addEventListener( 'compositionformat', function ( event ) {
            eventsA.push( event.applied );
        });
        editorB.addEventListener( 'compositionformat', function ( event ) {
            eventsB.push( event.applied );
        });
        try {
            editorA.setHTML( '<div>甲中乙</div>' );
            editorB.setHTML( '<div>丙丁戊</div>' );
            await hA.tick();
            hA.select( rootA.firstChild.firstChild, 1 );
            hB.select( rootB.firstChild.firstChild, 1 );
            hA.start();
            hB.start();

            editorA.bold();
            editorB.italic();
            check( editorA.hasFormat( 'B' ) === true &&
                editorA.hasFormat( 'I' ) === false,
                'editor A intent only on A' );
            check( editorB.hasFormat( 'I' ) === true &&
                editorB.hasFormat( 'B' ) === false,
                'editor B intent only on B' );

            rootA.firstChild.firstChild.data = '甲中文乙';
            hA.select( rootA.firstChild.firstChild, 3 );
            hA.input( '中文' );
            rootB.firstChild.firstChild.data = '丙丁戊';
            hB.select( rootB.firstChild.firstChild, 3 );
            hB.input( '丁戊' );
            await hA.tick();
            hA.end( '中文' );
            hB.end( '丁戊' );
            await hA.settle();

            check( eventsA.length === 1 && eventsA[0] === true &&
                eventsB.length === 1 && eventsB[0] === true,
                'each editor notifies once' );
            check( rootA.querySelector( 'b' ) &&
                rootA.querySelector( 'b' ).textContent === '中文' &&
                rootA.querySelector( 'i' ) === null,
                'editor A applied its own bold' );
            check( rootB.querySelector( 'i' ) &&
                rootB.querySelector( 'i' ).textContent === '丁戊' &&
                rootB.querySelector( 'b' ) === null,
                'editor B applied its own italic' );
        } finally {
            editorA.destroy();
            editorB.destroy();
            win.close();
        }
    });

    // 11. During composition, unsupported formats or an explicit range throw
    //     before any DOM, selection or history state changes.
    await run( 'unsupported commands throw before state changes', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        try {
            editor.setHTML( '<div>甲中乙</div>' );
            await h.tick();
            const text = root.firstChild.firstChild;
            h.select( text, 1 );
            h.start();
            const htmlBefore = root.innerHTML;
            const offsetBefore = editor.getSelection().startOffset;

            let otherFormatError = null;
            try { editor.changeFormat( { tag: 'U' } ); }
            catch ( error ) { otherFormatError = error; }
            check( otherFormatError && /composition/i.test(
                otherFormatError.message ),
                'other format throws during composition' );

            let rangeError = null;
            try { editor.changeFormat( { tag: 'B' }, null,
                editor.getSelection() ); }
            catch ( error ) { rangeError = error; }
            check( rangeError && /range/i.test( rangeError.message ),
                'explicit range throws during composition' );

            let underlineError = null;
            try { editor.underline(); }
            catch ( error ) { underlineError = error; }
            check( underlineError,
                'underline() surfaces the error during composition' );

            check( root.innerHTML === htmlBefore,
                'failed commands did not mutate the DOM' );
            check( root.querySelector( '#squire-selection-start' ) === null &&
                root.querySelector( '#squire-selection-end' ) === null,
                'failed commands inserted no bookmarks' );
            const selection = editor.getSelection();
            check( selection.startContainer === text &&
                selection.startOffset === offsetBefore,
                'failed commands did not change selection' );
            check( editor.hasFormat( 'B' ) === false &&
                editor.hasFormat( 'I' ) === false,
                'failed commands recorded no intent' );

            h.end( '' );
            await h.settle();
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 12. setHTML and destroy invalidate unsettled intents; late events cannot
    //     format new content.
    await run( 'setHTML and destroy invalidate intents', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
        });
        try {
            editor.setHTML( '<div>旧中旧</div>' );
            await h.tick();
            h.select( root.firstChild.firstChild, 1 );
            h.start();
            editor.bold();

            editor.setHTML( '<div>新内容</div>' );
            await h.tick();
            h.select( root.firstChild.firstChild, 2 );
            h.input( '新' );
            h.end( '新' );
            await h.settle();

            check( root.textContent === '新内容' &&
                root.querySelector( 'b' ) === null &&
                root.querySelector( 'i' ) === null,
                'setHTML discards pending intent' );
            check( events.length === 0,
                'late composition events after setHTML notify nothing' );
        } finally {
            editor.destroy();
            win.close();
        }

        const dom2 = createDom();
        const win2 = dom2.window;
        const root2 = win2.document.querySelector( '#editor' );
        const editor2 = new win2.Squire( root2 );
        const h2 = helpers( win2, root2, editor2 );
        const events2 = [];
        editor2.addEventListener( 'compositionformat', function ( event ) {
            events2.push( event.applied );
        });
        try {
            editor2.setHTML( '<div>旧中旧</div>' );
            await h2.tick();
            h2.select( root2.firstChild.firstChild, 1 );
            h2.start();
            editor2.italic();
            editor2.destroy();
            root2.firstChild.firstChild.data = '旧中文旧';
            h2.end( '中文' );
            h2.input( '中文', false );
            await h2.settle();

            check( root2.querySelector( 'i' ) === null &&
                root2.textContent === '旧中文旧',
                'destroy discards pending intent' );
            check( events2.length === 0,
                'late composition events after destroy notify nothing' );
        } finally {
            win2.close();
        }
    });

    // 13. `changeFormat` called without a range defers B/I the same way as the
    //     helper commands, and hasFormat with attributes is not shadowed by the
    //     intent.
    await run( 'changeFormat without range defers', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        const events = [];
        editor.addEventListener( 'compositionformat', function ( event ) {
            events.push( event.applied );
        });
        try {
            editor.setHTML( '<div>甲中乙</div>' );
            await h.tick();
            const text = root.firstChild.firstChild;
            h.select( text, 1 );
            h.start();

            editor.changeFormat( { tag: 'B' } );
            check( editor.hasFormat( 'B' ) === true,
                'changeFormat add intent visible' );
            editor.changeFormat( null, { tag: 'B' } );
            check( editor.hasFormat( 'B' ) === false,
                'changeFormat remove intent visible' );
            editor.changeFormat( { tag: 'I' }, null );
            check( editor.hasFormat( 'I' ) === true,
                'changeFormat italic intent visible' );
            check( editor.hasFormat( 'I', { class: 'x' } ) === false,
                'hasFormat with attributes is not layered with intent' );
            check( root.innerHTML === '<div>甲中乙<br></div>',
                'changeFormat deferral writes nothing to DOM' );

            text.data = '甲中文乙';
            h.select( text, 3 );
            h.input( '中文' );
            await h.tick();
            h.end( '中文' );
            await h.settle();

            check( events.length === 1 && events[0] === true,
                'changeFormat deferral applied once' );
            const italic = root.querySelector( 'i' );
            check( italic && italic.textContent === '中文' &&
                root.querySelector( 'b' ) === null &&
                root.textContent === '甲中文乙',
                'changeFormat deferral formats the word only' );
        } finally {
            editor.destroy();
            win.close();
        }
    });

    // 14. Outside a composition, ordinary formatting (including explicit
    //     ranges) keeps working unchanged.
    await run( 'normal formatting unaffected', async function ( check ) {
        const dom = createDom();
        const win = dom.window;
        const root = win.document.querySelector( '#editor' );
        const editor = new win.Squire( root );
        root.focus();
        const h = helpers( win, root, editor );
        try {
            editor.setHTML( '<div>甲中文乙</div>' );
            await h.tick();
            const text = root.firstChild.firstChild;
            const range = win.document.createRange();
            range.setStart( text, 1 );
            range.setEnd( text, 3 );
            editor.setSelection( range );
            h.setWindowSelection( range );
            editor.bold();
            await h.settle();
            check( root.querySelector( 'b' ) &&
                root.querySelector( 'b' ).textContent === '中文',
                'bold outside composition still works' );
            check( root.textContent === '甲中文乙',
                'normal bold leaves surrounding text unchanged' );
            editor.removeBold();
            await h.settle();
            check( root.querySelector( 'b' ) === null &&
                root.textContent === '甲中文乙',
                'removeBold outside composition still works' );
            check( editor.hasFormat( 'B' ) === false,
                'hasFormat reads the DOM outside composition' );
        } finally {
            editor.destroy();
            win.close();
        }
    });
};
