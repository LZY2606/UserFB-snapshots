/*
 * Mapped breakpoint coverage for the multi-generated-position source map flow.
 *
 * The offline host (task_support/host.mjs) provides only event services, settings and the
 * protocol transport with manually completable callbacks. Every position selection and
 * breakpoint/binding management decision below is exercised through the production
 * SourceMap / SourceMapResource / JavaScriptBreakpoint / DebuggerManager /
 * SourceCodeTextEditor code loaded by the host.
 */

import {createInspector} from '../task_support/host.mjs';

// The worker runs all six groups in one process, and the offline host loads the unmodified
// inspector sources with vm.runInThisContext, so a second createInspector() would redeclare
// the bare top-level classes. A single shared inspector with isolated scenarios is therefore
// used; each scenario resets the recorded protocol log and error list.
const h = await createInspector();
const {WI, manager, target} = h;

const EXAMPLE_MAPPINGS = 'KAIE,UAAA;;CAAA;AAAM';
const EXAMPLE_PAYLOAD = {
    version: 3,
    sources: ['src/a.js'],
    sourcesContent: ['const a = 1;'],
    names: [],
    mappings: EXAMPLE_MAPPINGS,
};

const B64_ALPHABET = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';

// Minimal signed VLQ encoder used only to build indexed-section fixtures. The mappings are
// still decoded by the production WI.SourceMap parser.
function vlqEncode(value)
{
    let sign = value < 0 ? 1 : 0;
    let bits = (Math.abs(value) << 1) | sign;
    let result = '';
    do {
        let chunk = bits & 0x1f;
        bits >>>= 5;
        if (bits !== 0)
            chunk |= 0x20;
        result += B64_ALPHABET[chunk];
    } while (bits !== 0);
    return result;
}

function mappingSegment(fields)
{
    return fields.map(vlqEncode).join('');
}

let scenarioSequence = 0;

async function scenario({id, startLine = 0, startColumn = 0, payload = EXAMPLE_PAYLOAD} = {})
{
    target.calls.length = 0;
    target.callbacks.length = 0;
    h.reportedErrors.length = 0;

    const scriptId = id || `script-scenario-${++scenarioSequence}`;
    const script = h.script({
        id: scriptId,
        url: `https://local.invalid/${scriptId}.js`,
        startLine,
        startColumn,
    });
    const map = await h.map(script, payload);
    const resource = map.resources[0];
    return {script, map, resource, url: resource.url};
}

function setCalls()
{
    return target.calls.filter((call) => call.kind === 'set');
}

function removeIds()
{
    return target.calls.filter((call) => call.kind === 'remove').map((call) => call.id);
}

function locationForCall(script, call)
{
    let location = call.args.location;
    return [{scriptId: script.id, lineNumber: location.lineNumber, columnNumber: location.columnNumber}];
}

function coordSet(locations)
{
    return new Set(locations.map((location) => `${location.lineNumber}:${location.columnNumber}`));
}

function sameStringSet(actual, expected)
{
    let actualSet = actual instanceof Set ? actual : new Set(actual);
    let expectedSet = new Set(expected);
    return actualSet.size === expectedSet.size && Array.from(actualSet).every((value) => expectedSet.has(value));
}

function resolvedCoordSet(breakpoint)
{
    return coordSet(breakpoint.resolvedLocations);
}

function respondSetCallbacks(script, ids)
{
    setCalls().forEach((call, index) => {
        h.respond(index, ids[index], locationForCall(script, call));
    });
}

// --- inverse ---------------------------------------------------------------

export async function inverse(c)
{
    let s = await scenario({id: 'inverse-example', startLine: 10, startColumn: 7});
    let {map, url} = s;

    const threeCopies = [[0, 5], [0, 15], [2, 1]];

    // The worked example from the task: original 4:2 repeats at 0:5, 0:15 and 2:1, and 4:8
    // maps to 3:0. Requests at columns 1 and 2 snap to the smallest eligible column (2).
    c.check(JSON.stringify(map.findGeneratedPositions(url, 4, 1)) === JSON.stringify(threeCopies),
        'findGeneratedPositions(4,1) binds the min eligible original column 2 and returns all three copies');
    c.check(JSON.stringify(map.findGeneratedPositions(url, 4, 2)) === JSON.stringify(threeCopies),
        'findGeneratedPositions(4,2) returns the same three generated positions');
    c.check(JSON.stringify(map.findGeneratedPositions(url, 4, 0)) === JSON.stringify(threeCopies),
        'column default 0 selection still snaps forward to column 2');
    c.check(JSON.stringify(map.findGeneratedPositions(url, 4, 3)) === JSON.stringify([[3, 0]]),
        'findGeneratedPositions(4,3) skips to the next original column 8 and returns 3:0');
    c.check(JSON.stringify(map.findGeneratedPositions(url, 4, 8)) === JSON.stringify([[3, 0]]),
        'findGeneratedPositions(4,8) returns the exact column candidate 3:0');
    c.check(JSON.stringify(map.findGeneratedPositions(url, 4, 9)) === '[]',
        'findGeneratedPositions(4,9) has no candidate and returns []');

    // The search is confined to the requested original line: no forward line jump and no
    // backward column fallback.
    c.check(JSON.stringify(map.findGeneratedPositions(url, 3, 0)) === '[]',
        'no candidates on original line 3 must not jump to line 4');
    c.check(JSON.stringify(map.findGeneratedPositions(url, 5, 0)) === '[]',
        'no candidates on original line 5 must not jump back to line 4');
    c.check(JSON.stringify(map.findGeneratedPositions(url, 4, 7)) === JSON.stringify([[3, 0]]),
        'column 7 (< 8) still selects column 8, never the earlier column 2');

    // Existing single-position inverse behavior is preserved.
    c.check(JSON.stringify(map.findGeneratedPosition(url, 4, 2)) === '[0,5]',
        'legacy findGeneratedPosition still returns the first generated position [0,5]');
    c.check(map.findOriginalPosition(0, 15)?.[1] === 4,
        'legacy forward display mapping still resolves 0:15 to original line 4');

    // Dedup identical pairs, sort by generated position, and ignore generated-only fragments.
    let dedupPayload = {
        version: 3,
        sources: ['s.js'],
        names: [],
        // Two identical [0,0] mappings for original 0:0, one [0,3] copy, then a
        // generated-only fragment on generated line 1 (no source/original position).
        mappings: 'AAAA,AAAA,GAAA;A',
    };
    let d = await scenario({id: 'inverse-dedup', payload: dedupPayload});
    c.check(JSON.stringify(d.map.findGeneratedPositions(d.url, 0, 0)) === JSON.stringify([[0, 0], [0, 3]]),
        'duplicate generated pairs are de-duplicated and results sorted by generated position');
    c.check(JSON.stringify(d.map.findGeneratedPositions(d.url, 1, 0)) === '[]',
        'a sourceless generated-only fragment never produces an original candidate');
}

// --- sections --------------------------------------------------------------

export async function sections(c)
{
    // Indexed map with two sections. Section A starts at offset (0,0); section B starts at
    // offset (10,2), so its first line's column offset (2) is folded into the decoded positions
    // by the production parser, while the section's second generated line resets column to 0.
    let sectionAMappings = [
        mappingSegment([3, 0, 2, 1]),   // [0,3]    <- original 2:1
        mappingSegment([6, 0, 0, 0]),   // [0,9]    <- original 2:1 (same column, same line)
    ].join(',') + ';' + mappingSegment([0, 0, 0, 3]); // [1,0] <- original 2:4

    let sectionBMappings = mappingSegment([0, 0, 2, 1]) + // [10,2] <- original 2:1 (offset col 2)
        ';' + mappingSegment([4, 0, 0, 0]);              // [11,4] <- original 2:1

    let payload = {
        version: 3,
        sections: [
            {offset: {line: 0, column: 0}, map: {version: 3, sources: ['src/a.js'], names: [], mappings: sectionAMappings}},
            {offset: {line: 10, column: 2}, map: {version: 3, sources: ['src/a.js'], names: [], mappings: sectionBMappings}},
        ],
    };

    let s = await scenario({id: 'sections-indexed', startLine: 0, startColumn: 0, payload});
    let {map, resource, url, script} = s;

    c.check(map.resources.length === 1, 'indexed sections sharing a source URL create one SourceMapResource keyed by resolved URL');
    c.check(url === 'https://local.invalid/src/a.js', 'source URL uses the resolved identity against the source mapping URL');

    c.check(JSON.stringify(map.findGeneratedPositions(url, 2, 1)) ===
        JSON.stringify([[0, 3], [0, 9], [10, 2], [11, 4]]),
        'indexed section line/column offsets are applied and all section copies are returned sorted');
    c.check(JSON.stringify(map.findGeneratedPositions(url, 2, 2)) === JSON.stringify([[1, 0]]),
        'indexed selection of the next original column (2:4) returns only [1,0]');
    c.check(JSON.stringify(map.findGeneratedPositions(url, 2, 5)) === '[]',
        'indexed map has no candidate beyond the last original column');
    c.check(JSON.stringify(map.findGeneratedPosition(url, 2, 0)) === '[0,3]',
        'legacy single-position lookup keeps working with indexed sections');

    // The manager must drive the same multi-binding flow for indexed maps and submit the
    // offset-folded generated coordinates directly (script start is 0:0 here).
    let bp = manager.addSourceMapBreakpoint(resource, 2, 1, {condition: 'section'});
    let calls = setCalls();
    c.check(calls.length === 4, 'indexed mapped breakpoint issues one setBreakpoint per candidate');
    c.check(JSON.stringify(calls.map((call) => call.args.location)) ===
        JSON.stringify([
            {scriptId: script.id, lineNumber: 0, columnNumber: 3},
            {scriptId: script.id, lineNumber: 0, columnNumber: 9},
            {scriptId: script.id, lineNumber: 10, columnNumber: 2},
            {scriptId: script.id, lineNumber: 11, columnNumber: 4},
        ]), 'indexed section offsets reach the protocol locations unchanged');
    c.check(calls.every((call) => call.args.options?.condition === 'section'),
        'breakpoint options apply to every indexed binding');

    respondSetCallbacks(script, ['sec-1', 'sec-2', 'sec-3', 'sec-4']);
    c.check(['sec-1', 'sec-2', 'sec-3', 'sec-4'].every((id) => manager.breakpointForIdentifier(id) === bp),
        'every indexed protocol id resolves to the same user breakpoint');
    c.check(bp.resolvedLocations.length === 4, 'all four indexed copies become resolved locations');

    manager.removeBreakpoint(bp);
    c.check(JSON.stringify(removeIds()) === JSON.stringify(['sec-1', 'sec-2', 'sec-3', 'sec-4']),
        'removing the indexed breakpoint removes all four protocol ids');
}

// --- install ---------------------------------------------------------------

export async function install(c)
{
    let s = await scenario({id: 'install-example', startLine: 10, startColumn: 7});
    let {resource, script} = s;

    let bp = manager.addSourceMapBreakpoint(resource, 4, 2, {
        condition: 'cond-x > 0',
        ignoreCount: 3,
        autoContinue: true,
    });

    c.check(bp instanceof WI.JavaScriptBreakpoint, 'addSourceMapBreakpoint returns a JavaScriptBreakpoint user object');
    c.check(manager.breakpoints.includes(bp), 'the user breakpoint is registered in the breakpoint list exactly once');
    c.check(manager.breakpoints.filter((breakpoint) => breakpoint.isSourceMapBreakpoint).length === 1,
        'only one mapped user breakpoint exists for the request');
    c.check(bp.sourceMapResource === resource, 'the breakpoint retains the original SourceMapResource');
    c.check(bp.originalLineNumber === 4 && bp.originalColumnNumber === 2, 'the breakpoint retains the original line/column');
    c.check(bp.scriptIdentifier === script.id && bp.target === script.target,
        'the breakpoint derives the owning script/target from the resource map');

    let calls = setCalls();
    c.check(calls.length === 3, 'three candidates produce three setBreakpoint calls');
    c.check(target.calls.every((call) => call.kind === 'set'), 'mapped bindings use Debugger.setBreakpoint (not setBreakpointByUrl)');
    c.check(JSON.stringify(calls.map((call) => call.args.location)) === JSON.stringify([
        {scriptId: script.id, lineNumber: 10, columnNumber: 12},
        {scriptId: script.id, lineNumber: 10, columnNumber: 22},
        {scriptId: script.id, lineNumber: 12, columnNumber: 1},
    ]), 'inline script start 10:7 offsets lines per row and columns only on generated line 0');
    c.check(calls.every((call) => call.args.options?.condition === 'cond-x > 0'
        && call.args.options.ignoreCount === 3
        && call.args.options.autoContinue === true),
        'condition/ignoreCount/autoContinue are sent with every binding');

    manager.removeBreakpoint(bp);

    // Column selection variants through the manager entry.
    async function bindAt(line, column)
    {
        let variant = await scenario({id: `install-col-${line}-${column}`, startLine: 10, startColumn: 7});
        let breakpoint = manager.addSourceMapBreakpoint(variant.resource, line, column);
        return {variant, breakpoint, calls: setCalls()};
    }

    let at1 = await bindAt(4, 1);
    c.check(at1.calls.length === 3 && JSON.stringify(at1.calls.map((call) => call.args.location)) === JSON.stringify([
        {scriptId: at1.variant.script.id, lineNumber: 10, columnNumber: 12},
        {scriptId: at1.variant.script.id, lineNumber: 10, columnNumber: 22},
        {scriptId: at1.variant.script.id, lineNumber: 12, columnNumber: 1},
    ]), 'request 4:1 binds the same three copies as 4:2');
    manager.removeBreakpoint(at1.breakpoint);

    let at3 = await bindAt(4, 3);
    c.check(at3.calls.length === 1 && JSON.stringify(at3.calls[0].args.location) === JSON.stringify(
        {scriptId: at3.variant.script.id, lineNumber: 13, columnNumber: 0}),
        'request 4:3 binds only 3:0 with line offset 10 and no column offset on generated line 3');
    manager.removeBreakpoint(at3.breakpoint);

    let at9 = await bindAt(4, 9);
    c.check(at9.calls.length === 0, 'request 4:9 produces no protocol calls');
    c.check(at9.breakpoint instanceof WI.JavaScriptBreakpoint && manager.breakpoints.includes(at9.breakpoint),
        'a request with no candidate still returns and keeps one unresolved user breakpoint');
    c.check(at9.breakpoint.resolved === false, 'zero-candidate breakpoint stays unresolved');
    manager.removeBreakpoint(at9.breakpoint);

    // The real SourceCodeTextEditor add-breakpoint delegate must route a SourceMapResource
    // column breakpoint through addSourceMapBreakpoint. Exercise the production prototype with
    // a minimal editor host (no CodeMirror page is constructed in the offline harness).
    let editorScenario = await scenario({id: 'install-editor', startLine: 10, startColumn: 7});
    let editor = Object.create(WI.SourceCodeTextEditor.prototype);
    editor._sourceCode = editorScenario.resource;
    editor._breakpointMap = {};
    editor._formatterSourceMap = null;
    editor._contentPopulated = true;
    editor._ignoreBreakpointAddedBreakpoint = null;
    editor._ignoreBreakpointRemovedBreakpoint = null;
    editor._ignoreAllBreakpointLocationUpdates = false;
    editor._addBreakpointWidgetsForLine = async () => {};

    let data = WI.SourceCodeTextEditor.prototype.textEditorBreakpointAdded.call(editor, editor, 4, 0);
    c.check(!!data && data.lineNumber === 4 && data.columnNumber === 0,
        'editor add returns the original source marker location 4:0');
    let editorBreakpoint = Object.values(editor._breakpointMap[4] || {})[0];
    c.check(editor._breakpointMap[4]?.[0] === editorBreakpoint && editorBreakpoint instanceof WI.JavaScriptBreakpoint
        && editorBreakpoint.isSourceMapBreakpoint,
        'editor line/column map holds the single mapped user breakpoint');
    c.check(manager.breakpoints.includes(editorBreakpoint), 'editor breakpoint went through the DebuggerManager entry');
    c.check(JSON.stringify(setCalls().map((call) => call.args.location)) === JSON.stringify([
        {scriptId: editorScenario.script.id, lineNumber: 10, columnNumber: 12},
        {scriptId: editorScenario.script.id, lineNumber: 10, columnNumber: 22},
        {scriptId: editorScenario.script.id, lineNumber: 12, columnNumber: 1},
    ]), 'editor column breakpoint at 4:0 installs all three generated bindings with inline offsets');
    manager.removeBreakpoint(editorBreakpoint);
}

// --- resolved --------------------------------------------------------------

export async function resolved(c)
{
    let s = await scenario({id: 'resolved-order', startLine: 10, startColumn: 7});
    let {script} = s;
    let bp = manager.addSourceMapBreakpoint(s.resource, 4, 2);

    // Responses arrive out of order: the third binding answers first.
    h.respond(2, 'res-c', locationForCall(script, setCalls()[2]));
    c.check(manager.breakpointForIdentifier('res-c') === bp, 'first out-of-order id is owned by the same user breakpoint');
    c.check(bp.resolvedLocations.length === 1, 'one resolved location after the first response');

    h.respond(0, 'res-a', locationForCall(script, setCalls()[0]));
    c.check(manager.breakpointForIdentifier('res-a') === bp, 'second out-of-order id is owned by the same user breakpoint');

    h.respond(1, 'res-b', locationForCall(script, setCalls()[1]));
    c.check(manager.breakpointForIdentifier('res-b') === bp, 'third out-of-order id is owned by the same user breakpoint');

    c.check(bp.resolved === true, 'the user breakpoint is resolved once any/all bindings succeed');
    c.check(bp.resolvedLocations.length === 3, 'all three distinct generated positions are shown as resolvedLocations');
    c.check(coordSet(bp.resolvedLocations).size === 3, 'resolved locations are distinct');
    c.check(sameStringSet(resolvedCoordSet(bp), ['10:12', '10:22', '12:1']),
        'resolved locations carry the submitted inline-offset coordinates');
    c.check(bp.resolvedLocations.every((location) => location.sourceCode === script),
        'resolved locations are attached to the owning script');

    manager.removeBreakpoint(bp);
    c.check(removeIds().length === 3, 'removal after resolution removes every successful id');

    // Partial failure: two bindings succeed, one set call fails.
    let p = await scenario({id: 'resolved-partial', startLine: 10, startColumn: 7});
    let partial = manager.addSourceMapBreakpoint(p.resource, 4, 2);
    h.respond(0, 'part-ok-1', locationForCall(p.script, setCalls()[0]));
    h.respond(1, 'part-bad', null, new Error('setBreakpoint rejected'));
    h.respond(2, 'part-ok-3', locationForCall(p.script, setCalls()[2]));

    c.check(partial.resolved === true, 'partial success still resolves the original marker');
    c.check(partial.resolvedLocations.length === 2, 'only successful bindings contribute resolved locations');
    c.check(sameStringSet(resolvedCoordSet(partial), ['10:12', '12:1']), 'the failed position is not faked as resolved');
    c.check(manager.breakpointForIdentifier('part-ok-1') === partial
        && manager.breakpointForIdentifier('part-ok-3') === partial, 'successful ids share the breakpoint');
    c.check(manager.breakpointForIdentifier('part-bad') === null, 'a failed response never registers a protocol id');
    c.check(h.reportedErrors.length === 1 && /setBreakpoint rejected/.test(h.reportedErrors[0].error?.message || ''),
        'the protocol error is reported through the fixed production reporter');

    manager.removeBreakpoint(partial);
    c.check(JSON.stringify(removeIds()) === JSON.stringify(['part-ok-1', 'part-ok-3']),
        'partial-failure removal only removes the successful bindings');
}

// --- lifecycle -------------------------------------------------------------

export async function lifecycle(c)
{
    // L1: two responses arrive, then the breakpoint is disabled; the third response is late and
    // must be recycled immediately. Re-enabling installs a fresh generation.
    {
        let s = await scenario({id: 'life-disable', startLine: 10, startColumn: 7});
        let bp = manager.addSourceMapBreakpoint(s.resource, 4, 2);

        h.respond(0, 'd-a', locationForCall(s.script, setCalls()[0]));
        h.respond(1, 'd-b', locationForCall(s.script, setCalls()[1]));
        c.check(bp.resolvedLocations.length === 2, 'L1 two bindings resolved before disable');

        bp.disabled = true;
        c.check(JSON.stringify(removeIds()) === JSON.stringify(['d-a', 'd-b']),
            'L1 disable removes all currently known successful ids');
        c.check(manager.breakpointForIdentifier('d-a') === null && manager.breakpointForIdentifier('d-b') === null,
            'L1 removed ids leave the identifier map');

        h.respond(2, 'd-c', locationForCall(s.script, setCalls()[2]));
        c.check(JSON.stringify(removeIds()) === JSON.stringify(['d-a', 'd-b', 'd-c']),
            'L1 a late success after disable is immediately removed with its own id');
        c.check(manager.breakpointForIdentifier('d-c') === null, 'L1 late id is recycled and not owned afterwards');
        c.check(manager.breakpoints.includes(bp), 'L1 disabled user breakpoint remains in the breakpoint list');
        c.check(bp.resolvedLocations.length === 2, 'L1 the late binding does not add a resolved location');

        bp.disabled = false;
        c.check(setCalls().length === 6, 'L1 re-enable issues a fresh generation of three set calls');
        h.respond(3, 'e-a', locationForCall(s.script, setCalls()[3]));
        h.respond(4, 'e-b', locationForCall(s.script, setCalls()[4]));
        h.respond(5, 'e-c', locationForCall(s.script, setCalls()[5]));
        c.check(['e-a', 'e-b', 'e-c'].every((id) => manager.breakpointForIdentifier(id) === bp),
            'L1 re-enabled ids all belong to the same breakpoint');
        c.check(bp.resolvedLocations.length === 3, 'L1 re-enable resolves the new generation');

        manager.removeBreakpoint(bp);
        c.check(JSON.stringify(removeIds()) === JSON.stringify(['d-a', 'd-b', 'd-c', 'e-a', 'e-b', 'e-c']),
            'L1 final delete removes the re-enabled generation ids without duplicate removals');
    }

    // L2: delete while the third set callback is still pending; its late success must be
    // removed immediately and must not re-enter the list or restore marker state.
    {
        let s = await scenario({id: 'life-delete', startLine: 10, startColumn: 7});
        let addedEvents = 0;
        let removedEvents = 0;
        let onAdded = () => { ++addedEvents; };
        let onRemoved = () => { ++removedEvents; };
        manager.addEventListener(WI.DebuggerManager.Event.BreakpointAdded, onAdded, manager);
        manager.addEventListener(WI.DebuggerManager.Event.BreakpointRemoved, onRemoved, manager);

        let bp = manager.addSourceMapBreakpoint(s.resource, 4, 2);
        c.check(addedEvents === 1, 'L2 one BreakpointAdded event for the single user breakpoint');

        h.respond(0, 'del-a', locationForCall(s.script, setCalls()[0]));
        h.respond(1, 'del-b', locationForCall(s.script, setCalls()[1]));

        manager.removeBreakpoint(bp);
        c.check(removedEvents === 1, 'L2 one BreakpointRemoved event');
        c.check(!manager.breakpoints.includes(bp), 'L2 breakpoint leaves the list on delete');
        c.check(JSON.stringify(removeIds()) === JSON.stringify(['del-a', 'del-b']),
            'L2 delete removes the two bound ids');

        h.respond(2, 'del-c', locationForCall(s.script, setCalls()[2]));
        c.check(JSON.stringify(removeIds()) === JSON.stringify(['del-a', 'del-b', 'del-c']),
            'L2 the third late success is immediately removed');
        c.check(!manager.breakpoints.includes(bp) && manager.breakpoints.filter((b) => b === bp).length === 0,
            'L2 the late response does not re-enter the breakpoint list');
        c.check(manager.breakpointForIdentifier('del-c') === null, 'L2 late deleted-generation id is not owned');
        c.check(bp.resolvedLocations.length === 2, 'L2 late response does not restore resolved marker state');
        c.check(addedEvents === 1, 'L2 no BreakpointAdded is re-dispatched by the late response');

        manager.removeEventListener(WI.DebuggerManager.Event.BreakpointAdded, onAdded, manager);
        manager.removeEventListener(WI.DebuggerManager.Event.BreakpointRemoved, onRemoved, manager);
    }

    // L3: changing the condition (then an action) removes all current ids and re-sets all
    // candidates; old callbacks arriving late may only recycle their own old ids and must
    // never remove the new generation's bindings.
    {
        let s = await scenario({id: 'life-options', startLine: 10, startColumn: 7});
        let bp = manager.addSourceMapBreakpoint(s.resource, 4, 2, {condition: 'old-condition'});

        h.respond(0, 'o1', locationForCall(s.script, setCalls()[0]));

        bp.condition = 'new-condition';
        let calls = setCalls();
        c.check(calls.length === 6, 'L3 condition change re-sets all three candidates (six set calls total)');
        c.check(calls.slice(0, 3).every((call) => call.args.options?.condition === 'old-condition'),
            'L3 old-generation calls carry the old condition');
        c.check(calls.slice(3, 6).every((call) => call.args.options?.condition === 'new-condition'),
            'L3 new-generation calls carry the new condition');
        c.check(JSON.stringify(removeIds()) === JSON.stringify(['o1']),
            'L3 condition change removes the one already-bound old id');

        // Old-generation responses arrive after the new calls were issued.
        h.respond(1, 'o2', locationForCall(s.script, calls[1]));
        h.respond(2, 'o3', locationForCall(s.script, calls[2]));
        c.check(JSON.stringify(removeIds()) === JSON.stringify(['o1', 'o2', 'o3']),
            'L3 late old callbacks are recycled with their own ids only');
        c.check(manager.breakpointForIdentifier('o2') === null && manager.breakpointForIdentifier('o3') === null,
            'L3 recycled old ids leave the identifier map');

        // New-generation responses also arrive out of order.
        h.respond(5, 'n3', locationForCall(s.script, calls[5]));
        h.respond(3, 'n1', locationForCall(s.script, calls[3]));
        h.respond(4, 'n2', locationForCall(s.script, calls[4]));
        c.check(['n1', 'n2', 'n3'].every((id) => manager.breakpointForIdentifier(id) === bp),
            'L3 new-generation ids all attribute to the same user breakpoint');
        c.check(!removeIds().some((id) => ['n1', 'n2', 'n3'].includes(id)),
            'L3 old-callback recycling never removes new bindings');
        c.check(bp.resolvedLocations.length === 3, 'L3 new generation ends with three resolved locations');

        // Adding an action goes through the same editable-property re-set path and must fan the
        // action options out to every binding while removing all current ids.
        let action = new WI.BreakpointAction(WI.BreakpointAction.Type.Log, {data: 'trace-message'});
        bp.addAction(action);
        calls = setCalls();
        c.check(calls.length === 9, 'L3 action change re-sets all three candidates (nine set calls total)');
        let actionCalls = calls.slice(6, 9);
        c.check(actionCalls.length === 3 && actionCalls.every((call) =>
            Array.isArray(call.args.options?.actions)
            && call.args.options.actions[0].type === 'log'
            && call.args.options.actions[0].data === 'trace-message'),
            'L3 actions are applied to every re-set binding');
        c.check(sameStringSet(removeIds().slice(3), ['n1', 'n2', 'n3']),
            'L3 action change removes all three current new-generation ids (order follows response registration)');

        h.respond(6, 'a1', locationForCall(s.script, calls[6]));
        h.respond(7, 'a2', locationForCall(s.script, calls[7]));
        h.respond(8, 'a3', locationForCall(s.script, calls[8]));
        c.check(['a1', 'a2', 'a3'].every((id) => manager.breakpointForIdentifier(id) === bp),
            'L3 action-generation ids attribute to the same breakpoint');

        manager.removeBreakpoint(bp);
        c.check(['a1', 'a2', 'a3'].every((id) => removeIds().includes(id)),
            'L3 final delete removes the action-generation ids');
        c.check(h.reportedErrors.length === 0, 'L3 interleaved ordering produces no internal errors');
    }
}

// --- legacy ----------------------------------------------------------------

export async function legacy(c)
{
    // The upstream single-position mapped flow: a plain JavaScriptBreakpoint built from the
    // resource location still installs one setBreakpointByUrl binding and resolves normally.
    let s = await scenario({id: 'legacy-mapped', startLine: 10, startColumn: 7});
    let {map, resource, url, script} = s;

    c.check(JSON.stringify(map.findGeneratedPosition(url, 4, 2)) === '[0,5]',
        'legacy inverse query still picks the first generated location');
    c.check(map.findOriginalPosition(0, 15)?.[1] === 4,
        'legacy forward display mapping is unchanged');

    let location = resource.createSourceCodeLocation(4, 2);
    c.check(location.lineNumber === 10 && location.columnNumber === 12,
        'legacy resource location still applies the inline script start offset');

    let breakpoint = new WI.JavaScriptBreakpoint(location, {condition: 'x > 0'});
    manager.addBreakpoint(breakpoint);
    c.check(target.calls.length === 1 && target.calls[0].kind === 'url',
        'legacy breakpoint still installs exactly one setBreakpointByUrl call');
    c.check(target.calls[0].args.url === script.url
        && target.calls[0].args.lineNumber === 10
        && target.calls[0].args.columnNumber === 12
        && target.calls[0].args.options?.condition === 'x > 0',
        'legacy URL call carries the single mapped location and options');

    h.respond(0, 'legacy-bp-1', [{scriptId: script.id, lineNumber: 10, columnNumber: 12}]);
    c.check(manager.breakpointForIdentifier('legacy-bp-1') === breakpoint,
        'legacy callback records protocol ownership');
    c.check(breakpoint.resolvedLocations.length === 1, 'legacy breakpoint keeps one resolved location');

    manager.removeBreakpoint(breakpoint);
    c.check(target.calls.some((call) => call.kind === 'remove' && call.id === 'legacy-bp-1'),
        'legacy removal reaches the protocol with its single id');
    c.check(h.reportedErrors.length === 0, 'legacy mapped path reports no internal errors');

    // A URL breakpoint for a script that has not loaded yet keeps the original URL-based path;
    // an empty resolved-location list (the backend matching nothing yet) must stay unresolved.
    let urlBreakpoint = WI.JavaScriptBreakpoint.fromJSON({
        contentIdentifier: 'https://example.com/unloaded.js',
        lineNumber: 7,
        columnNumber: 3,
        condition: 'y > 1',
    });
    manager.addBreakpoint(urlBreakpoint);
    let urlCall = target.calls.filter((call) => call.kind === 'url').at(-1);
    c.check(urlCall.args.url === 'https://example.com/unloaded.js'
        && urlCall.args.lineNumber === 7
        && urlCall.args.columnNumber === 3
        && urlCall.args.options?.condition === 'y > 1',
        'unloaded-script URL breakpoint still uses setBreakpointByUrl with original coordinates');

    let urlCallbackIndex = target.callbacks.length - 1;
    h.respond(urlCallbackIndex, 'url-bp-1', []);
    c.check(manager.breakpointForIdentifier('url-bp-1') === urlBreakpoint,
        'URL breakpoint protocol id is owned by the same breakpoint');
    c.check(urlBreakpoint.resolvedLocations.length === 0 && urlBreakpoint.resolved === false,
        'unloaded URL breakpoint stays unresolved without fabricated locations');

    manager.removeBreakpoint(urlBreakpoint);
    c.check(target.calls.some((call) => call.kind === 'remove' && call.id === 'url-bp-1'),
        'URL breakpoint removal reaches the protocol');

    // The new entry points exist while the legacy behavior above is untouched.
    c.check(typeof WI.SourceMap.prototype.findGeneratedPositions === 'function',
        'SourceMap.findGeneratedPositions is exported on the production class');
    c.check(typeof manager.addSourceMapBreakpoint === 'function',
        'DebuggerManager.addSourceMapBreakpoint is available on the production manager');
    c.check(manager.breakpoints.length === 0,
        'every scenario breakpoint was removed; the shared manager list is clean');
    c.check(h.reportedErrors.length === 0,
        'legacy group finishes without reported internal errors');
}
