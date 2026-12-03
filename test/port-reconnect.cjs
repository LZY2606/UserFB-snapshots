'use strict';
/*
 * Identity-preserving link rewire + cross-boundary type checks.
 *
 * Three groups:
 *   boundary - subgraph alias type traversal (wildcards, fan-out, loops...)
 *   rewire   - LGraph.reconnectLink semantics and LLink identity
 *   canvas   - collapsed subgraph panel layout and the drag gesture
 *
 * Every case receives { assert, load }; assert calls are counted by the
 * runner so a case without a real assertion fails the suite.
 */

function registerTypes(LiteGraph) {
    function Source() {
        this.addOutput('value', 'number');
    }
    Source.prototype.onExecute = function () {
        this.setOutputData(0, 7);
    };

    function Sink(type) {
        this.addInput('value', type);
    }
    Sink.prototype.onExecute = function () {
        this.seen = this.getInputData(0);
    };

    function NumberSink() {
        Sink.call(this, 'number');
    }
    NumberSink.prototype.onExecute = Sink.prototype.onExecute;

    function StringSink() {
        Sink.call(this, 'string');
    }
    StringSink.prototype.onExecute = Sink.prototype.onExecute;

    //ordinary compute node: number enters, an independent string leaves
    function Converter() {
        this.addInput('in', 'number');
        this.addOutput('out', 'string');
    }
    Converter.prototype.onExecute = function () {
        this.setOutputData(0, String(this.getInputData(0)));
    };

    //two inputs so slot renumbering can be exercised
    function TwoInputs() {
        this.addInput('first', 'number');
        this.addInput('second', 'number');
    }

    LiteGraph.registerNodeType('pr/source', Source);
    LiteGraph.registerNodeType('pr/number_sink', NumberSink);
    LiteGraph.registerNodeType('pr/string_sink', StringSink);
    LiteGraph.registerNodeType('pr/converter', Converter);
    LiteGraph.registerNodeType('pr/two_inputs', TwoInputs);

    return { Source, NumberSink, StringSink, Converter, TwoInputs };
}

function helpers(LiteGraph, LGraph) {
    function add(graph, type) {
        const node = LiteGraph.createNode(type);
        graph.add(node);
        return node;
    }
    function input(graph, name, type) {
        const node = add(graph, 'graph/input');
        node.setProperty('name', name);
        node.setProperty('type', type);
        return node;
    }
    function output(graph, name, type) {
        const node = add(graph, 'graph/output');
        node.setProperty('name', name);
        node.setProperty('type', type);
        return node;
    }
    function subgraph(graph) {
        return add(graph, 'graph/subgraph');
    }
    return { add, input, output, subgraph };
}

/* ---- minimal browser-ish environment for LGraphCanvas ----------------- */

function makeBrowserEnv() {
    const noop = function () {};
    const recordingContext = () => {
        const target = {
            measureText: (t) => ({ width: String(t || '').length * 7 }),
            createLinearGradient: () => ({ addColorStop: noop }),
            getImageData: () => ({ data: [] }),
            isPointInPath: () => false
        };
        return new Proxy(target, {
            get(t, k) {
                if (k in t) return t[k];
                return noop;
            },
            set(t, k, v) {
                t[k] = v;
                return true;
            }
        });
    };

    const ctx2d = recordingContext();
    const documentListeners = {};
    const canvasListeners = {};
    const document = {
        addEventListener: (t, f) => {
            documentListeners[t] = f;
        },
        removeEventListener: noop,
        querySelectorAll: () => [],
        createElement: () => ({
            width: 0,
            height: 0,
            style: {},
            classList: { add: noop, remove: noop },
            appendChild: noop,
            removeChild: noop,
            getContext: () => ctx2d,
            addEventListener: noop,
            removeEventListener: noop,
            setAttribute: noop,
            getBoundingClientRect: () => ({ left: 0, top: 0 })
        }),
        getElementById: () => null,
        body: { appendChild: noop, removeChild: noop }
    };
    const win = {
        document,
        addEventListener: noop,
        removeEventListener: noop,
        requestAnimationFrame: () => 0,
        cancelAnimationFrame: noop,
        PointerEvent: function () {},
        devicePixelRatio: 1
    };
    document.defaultView = win;
    const canvas = {
        width: 1000,
        height: 800,
        style: {},
        className: '',
        tabIndex: 0,
        addEventListener: (t, f) => {
            canvasListeners[t] = f;
        },
        removeEventListener: noop,
        focus: noop,
        getContext: () => ctx2d,
        getBoundingClientRect: () => ({
            left: 0,
            top: 0,
            width: 1000,
            height: 800
        }),
        ownerDocument: document
    };
    return { win, document, canvas, recordingContext };
}

function makeCanvas(realm, graph) {
    const env = makeBrowserEnv();
    //expose the minimal browser globals inside the existing vm realm so the
    //production LGraphCanvas code runs unchanged while sharing graph classes
    realm.window = env.win;
    realm.document = env.document;
    realm.Image = function () {};
    const canvas = new realm.LGraphCanvas(env.canvas, null, {
        skip_render: true,
        skip_events: true
    });
    if (graph) {
        canvas.setGraph(graph, true);
        canvas.visible_nodes = graph._nodes.slice();
    }
    return { canvas, env };
}

function mouseEvent(x, y) {
    return {
        which: 1,
        isPrimary: true,
        clientX: x,
        clientY: y,
        preventDefault() {},
        stopPropagation() {},
        stopImmediatePropagation() {}
    };
}

function keyEvent(keyCode) {
    return {
        type: 'keydown',
        keyCode,
        target: { localName: 'body' },
        preventDefault() {},
        stopPropagation() {},
        stopImmediatePropagation() {}
    };
}

const cases = [];

//results come from inside the vm realm, so compare their shape explicitly
function assertResult(assert, result, ok) {
    assert.equal(result.ok, ok);
    if (ok) {
        assert.equal(result.reason, null);
    } else {
        assert.equal(typeof result.reason, 'string');
        assert.ok(result.reason.length > 0);
    }
}

/* ============================ boundary group =========================== */

cases.push({
    group: 'boundary',
    name: 'double wildcard chain ending in string is rejected, number ending accepted',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        //outer-first ordering: shell connection attempted while the inner
        //number -> * -> * -> string chain already exists
        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const outer = h.subgraph(g);
        const inlet = h.input(outer.subgraph, 'outer', '*');
        const inner = h.subgraph(outer.subgraph);
        const deep = h.input(inner.subgraph, 'inner', '*');
        const stringSink = h.add(inner.subgraph, 'pr/string_sink');
        assert.ok(deep.connect(0, stringSink, 0));
        assert.ok(inlet.connect(0, inner, inner.findInputSlot('inner')));
        assert.equal(
            src.connect(0, outer, outer.findInputSlot('outer')),
            null,
            'wildcard chain reaching a string terminal must be rejected'
        );
        const check = LiteGraph.checkCrossBoundaryConnection(
            src,
            0,
            outer,
            outer.findInputSlot('outer')
        );
        assert.equal(check.ok, false);
        assert.equal(typeof check.reason, 'string');
        assert.ok(check.reason.length > 0);

        //repair the last terminal: same outer connection now succeeds
        stringSink.disconnectInput(0);
        const numberSink = h.add(inner.subgraph, 'pr/number_sink');
        assert.ok(deep.connect(0, numberSink, 0));
        assert.ok(
            src.connect(0, outer, outer.findInputSlot('outer')),
            'chain ending in number must be accepted'
        );
        g.runStep(1, false);
        assert.equal(numberSink.seen, 7);
    }
});

cases.push({
    group: 'boundary',
    name: 'inner-first ordering also leaves no violating connection',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const outer = h.subgraph(g);
        h.input(outer.subgraph, 'outer', '*');
        const inner = h.subgraph(outer.subgraph);
        h.input(inner.subgraph, 'inner', '*');
        const stringSink = h.add(inner.subgraph, 'pr/string_sink');
        const deep = inner.subgraph._nodes.find((n) => n.type === 'graph/input');
        const inlet = outer.subgraph._nodes.find(
            (n) => n.type === 'graph/input'
        );
        assert.ok(deep.connect(0, stringSink, 0));
        assert.ok(inlet.connect(0, inner, inner.findInputSlot('inner')));
        //the violating outer connection must not be created
        assert.equal(
            src.connect(0, outer, outer.findInputSlot('outer')),
            null
        );
        assert.equal(outer.inputs[0].link, null);
    }
});

cases.push({
    group: 'boundary',
    name: 'fan-out checks every branch, not just one terminal',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const box = h.subgraph(g);
        const gi = h.input(box.subgraph, 'p', '*');
        const nTerminal = h.add(box.subgraph, 'pr/number_sink');
        const sTerminal = h.add(box.subgraph, 'pr/string_sink');
        assert.ok(gi.connect(0, nTerminal, 0));
        assert.ok(gi.connect(0, sTerminal, 0));
        const check = LiteGraph.checkCrossBoundaryConnection(
            src,
            0,
            box,
            box.findInputSlot('p')
        );
        assert.equal(check.ok, false);
        assert.ok(check.reason.indexOf('string') !== -1);
        assert.equal(src.connect(0, box, box.findInputSlot('p')), null);

        //removing the offending branch makes the remaining one valid
        sTerminal.disconnectInput(0);
        assert.ok(
            LiteGraph.checkCrossBoundaryConnection(
                src,
                0,
                box,
                box.findInputSlot('p')
            ).ok
        );
    }
});

cases.push({
    group: 'boundary',
    name: 'a normal converter node breaks the path and is legal',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const box = h.subgraph(g);
        const gi = h.input(box.subgraph, 'cin', '*');
        const converter = h.add(box.subgraph, 'pr/converter');
        const go = h.output(box.subgraph, 'cout', '*');
        assert.ok(gi.connect(0, converter, 0));
        assert.ok(converter.connect(0, go, 0));
        assert.ok(
            LiteGraph.checkCrossBoundaryConnection(
                src,
                0,
                box,
                box.findInputSlot('cin')
            ).ok
        );
        assert.ok(src.connect(0, box, box.findInputSlot('cin')));
        const outerSink = h.add(g, 'pr/string_sink');
        assert.ok(
            box.connect(box.findOutputSlot('cout'), outerSink, 0)
        );
        g.runStep(1, false);
        assert.equal(outerSink.seen, '7');
    }
});

cases.push({
    group: 'boundary',
    name: 'same local node ids and port names in different subgraphs stay distinct',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const numberBox = h.subgraph(g);
        const stringBox = h.subgraph(g);
        h.input(numberBox.subgraph, 'z', 'number');
        h.input(stringBox.subgraph, 'z', 'string');
        //the inner boundary nodes share an id and a port name...
        const innerA = numberBox.subgraph._nodes.find(
            (n) => n.type === 'graph/input'
        );
        const innerB = stringBox.subgraph._nodes.find(
            (n) => n.type === 'graph/input'
        );
        assert.equal(innerA.id, innerB.id);
        assert.equal(innerA.properties.name, innerB.properties.name);
        //...but they must never be treated as the same endpoint
        assert.ok(
            LiteGraph.checkCrossBoundaryConnection(
                src,
                0,
                numberBox,
                numberBox.findInputSlot('z')
            ).ok
        );
        assert.equal(
            LiteGraph.checkCrossBoundaryConnection(
                src,
                0,
                stringBox,
                stringBox.findInputSlot('z')
            ).ok,
            false
        );
        assert.ok(src.connect(0, numberBox, numberBox.findInputSlot('z')));
        assert.equal(
            src.connect(0, stringBox, stringBox.findInputSlot('z')),
            null
        );
    }
});

cases.push({
    group: 'boundary',
    name: 'unconnected interfaces are judged by their declaration only',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const declared = h.subgraph(g);
        //shell declares a number input but no inner graph/input consumes it
        declared.addInput('alone', 'number');
        assert.equal(
            LiteGraph.checkCrossBoundaryConnection(
                src,
                0,
                declared,
                declared.findInputSlot('alone')
            ).ok,
            true
        );
        const stringSrc = (function () {
            function S() {
                this.addOutput('value', 'string');
            }
            S.prototype.onExecute = function () {
                this.setOutputData(0, 'txt');
            };
            LiteGraph.registerNodeType('pr/string_source', S);
            return h.add(g, 'pr/string_source');
        })();
        assert.equal(
            LiteGraph.checkCrossBoundaryConnection(
                stringSrc,
                0,
                declared,
                declared.findInputSlot('alone')
            ).ok,
            false
        );

        const wildcardBox = h.subgraph(g);
        wildcardBox.addInput('free', '*');
        assert.ok(
            LiteGraph.checkCrossBoundaryConnection(
                stringSrc,
                0,
                wildcardBox,
                wildcardBox.findInputSlot('free')
            ).ok
        );
    }
});

cases.push({
    group: 'boundary',
    name: 'boundary alias loops terminate instead of looping forever',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const box = h.subgraph(g);
        const gi = h.input(box.subgraph, 'loop', '*');
        const go = h.output(box.subgraph, 'loop', '*');
        assert.ok(gi.connect(0, go, 0));
        //feed the shell output back into its own input: a raw back-edge LLink
        //(normal connect refuses same-node loopback, serialized graphs can still
        //contain such boundary cycles and the traversal must terminate on them)
        const backId = ++g.last_link_id;
        const backLink = new realm.LiteGraph.LLink(
            backId,
            '*',
            box.id,
            box.findOutputSlot('loop'),
            box.id,
            box.findInputSlot('loop')
        );
        g.links[backId] = backLink;
        box.outputs[box.findOutputSlot('loop')].links = [backId];
        box.inputs[box.findInputSlot('loop')].link = backId;
        let result;
        assert.doesNotThrow(() => {
            result = LiteGraph.checkCrossBoundaryConnection(
                src,
                0,
                box,
                box.findInputSlot('loop')
            );
        });
        assert.equal(typeof result.ok, 'boolean');
    }
});

cases.push({
    group: 'boundary',
    name: 'same-name boundary nodes are all inspected',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const box = h.subgraph(g);
        //two graph/input nodes claim the same shell slot name "p"
        const a = h.input(box.subgraph, 'p', '*');
        const b = h.input(box.subgraph, 'p', '*');
        const goodSink = h.add(box.subgraph, 'pr/number_sink');
        const badSink = h.add(box.subgraph, 'pr/string_sink');
        assert.ok(a.connect(0, goodSink, 0));
        assert.ok(b.connect(0, badSink, 0));
        assert.equal(
            LiteGraph.checkCrossBoundaryConnection(
                src,
                0,
                box,
                box.findInputSlot('p')
            ).ok,
            false
        );
        badSink.disconnectInput(0);
        assert.ok(
            LiteGraph.checkCrossBoundaryConnection(
                src,
                0,
                box,
                box.findInputSlot('p')
            ).ok
        );
    }
});

cases.push({
    group: 'boundary',
    name: 'type names compare case-insensitively',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const box = h.subgraph(g);
        h.input(box.subgraph, 'cased', 'NuMbEr');
        assert.ok(
            LiteGraph.checkCrossBoundaryConnection(
                src,
                0,
                box,
                box.findInputSlot('cased')
            ).ok
        );
        assert.ok(src.connect(0, box, box.findInputSlot('cased')));
    }
});

cases.push({
    group: 'boundary',
    name: 'event and comma-union ports are unsupported by the strict check but keep legacy connect',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        //event ports: strict check refuses with a reason, legacy connect works
        const g = new LGraph();
        function EventOut() {
            this.addOutput('evt', LiteGraph.EVENT);
        }
        function ActionIn() {
            this.addInput('act', LiteGraph.ACTION);
        }
        LiteGraph.registerNodeType('pr/event_out', EventOut);
        LiteGraph.registerNodeType('pr/action_in', ActionIn);
        const eo = h.add(g, 'pr/event_out');
        const ai = h.add(g, 'pr/action_in');
        const eventCheck = LiteGraph.checkCrossBoundaryConnection(eo, 0, ai, 0);
        assert.equal(eventCheck.ok, false);
        assert.ok(eventCheck.reason.length > 0);
        assert.ok(eo.connect(0, ai, 0), 'legacy event connect must still work');

        //comma union: unsupported reason on the strict path, legacy connect kept
        function UnionIn() {
            this.addInput('u', 'number,string');
        }
        LiteGraph.registerNodeType('pr/union_in', UnionIn);
        const src = h.add(g, 'pr/source');
        const ui = h.add(g, 'pr/union_in');
        const unionCheck = LiteGraph.checkCrossBoundaryConnection(src, 0, ui, 0);
        assert.equal(unionCheck.ok, false);
        assert.ok(unionCheck.reason.length > 0);
        assert.ok(src.connect(0, ui, 0), 'legacy comma-union connect must still work');
    }
});

cases.push({
    group: 'boundary',
    name: 'a shell output aliases its inner graph/output feed in both directions',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const box = h.subgraph(g);
        const innerSource = h.add(box.subgraph, 'pr/source');
        const go = h.output(box.subgraph, 'q', '*');
        assert.ok(innerSource.connect(0, go, 0));
        const stringSink = h.add(g, 'pr/string_sink');
        const numberSink = h.add(g, 'pr/number_sink');

        //origin is the shell output: the inner number feed must be visible
        assert.equal(
            LiteGraph.checkCrossBoundaryConnection(
                box,
                box.findOutputSlot('q'),
                stringSink,
                0
            ).ok,
            false
        );
        assert.ok(
            LiteGraph.checkCrossBoundaryConnection(
                box,
                box.findOutputSlot('q'),
                numberSink,
                0
            ).ok
        );
        assert.equal(
            box.connect(box.findOutputSlot('q'), stringSink, 0),
            null,
            'connect must refuse the string target'
        );
        assert.ok(box.connect(box.findOutputSlot('q'), numberSink, 0));

        //the independent string output of an ordinary converter is still legal
        const box2 = h.subgraph(g);
        const gi2 = h.input(box2.subgraph, 'p', '*');
        const converter = h.add(box2.subgraph, 'pr/converter');
        const go2 = h.output(box2.subgraph, 'r', '*');
        assert.ok(gi2.connect(0, converter, 0));
        assert.ok(converter.connect(0, go2, 0));
        const outerSource = h.add(g, 'pr/source');
        assert.ok(outerSource.connect(0, box2, box2.findInputSlot('p')));
        assert.ok(
            LiteGraph.checkCrossBoundaryConnection(
                box2,
                box2.findOutputSlot('r'),
                stringSink,
                0
            ).ok,
            'a normal node output does not inherit the input type'
        );
    }
});

cases.push({
    group: 'boundary',
    name: 'a rejected connect never removes the link already on the input',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const numberSource = h.add(g, 'pr/source');
        const holder = h.add(g, 'pr/number_sink');
        const existingLink = numberSource.connect(0, holder, 0);
        assert.ok(existingLink);

        //a second number source whose path reaches a string terminal
        const secondNumberSource = h.add(g, 'pr/source');
        const box = h.subgraph(g);
        const gi = h.input(box.subgraph, 'p', '*');
        const stringTerminal = h.add(box.subgraph, 'pr/string_sink');
        assert.ok(gi.connect(0, stringTerminal, 0));

        //the boundary-violating candidate must not create any link
        assert.equal(
            secondNumberSource.connect(0, box, box.findInputSlot('p')),
            null
        );
        assert.equal(box.inputs[0].link, null);

        //direct type mismatch on an occupied input: existing link survives too
        function StringSource() {
            this.addOutput('value', 'string');
        }
        StringSource.prototype.onExecute = function () {
            this.setOutputData(0, 'txt');
        };
        LiteGraph.registerNodeType('pr/string_source2', StringSource);
        const stringSource = h.add(g, 'pr/string_source2');
        assert.equal(stringSource.connect(0, holder, 0), null);
        assert.equal(holder.inputs[0].link, existingLink.id);
        assert.equal(g.links[existingLink.id].target_id, holder.id);
    }
});

cases.push({
    group: 'boundary',
    name: 'collapse and expand do not change the type judgment',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const outer = h.subgraph(g);
        const inlet = h.input(outer.subgraph, 'outer', '*');
        const inner = h.subgraph(outer.subgraph);
        const deep = h.input(inner.subgraph, 'inner', '*');
        const stringSink = h.add(inner.subgraph, 'pr/string_sink');
        assert.ok(deep.connect(0, stringSink, 0));
        assert.ok(inlet.connect(0, inner, inner.findInputSlot('inner')));
        const slot = outer.findInputSlot('outer');

        const judge = () =>
            LiteGraph.checkCrossBoundaryConnection(src, 0, outer, slot).ok;
        assert.equal(judge(), false);
        outer.collapse();
        assert.equal(judge(), false);
        outer.collapse(); //expand again
        assert.equal(judge(), false);

        stringSink.disconnectInput(0);
        const numberSink = h.add(inner.subgraph, 'pr/number_sink');
        assert.ok(deep.connect(0, numberSink, 0));
        outer.collapse();
        assert.equal(judge(), true);
        assert.ok(src.connect(0, outer, slot));
    }
});

/* ============================= rewire group ============================= */

cases.push({
    group: 'rewire',
    name: 'successful rewire preserves the LLink object, id and cached data',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const a = h.add(g, 'pr/number_sink');
        const b = h.add(g, 'pr/number_sink');
        const link = src.connect(0, a, 0);
        link._data = { cached: 42 };
        const linkObject = g.links[link.id];

        const result = g.reconnectLink(link.id, b.id, 0);
        assertResult(assert, result, true);
        assert.equal(g.links[link.id], linkObject, 'same LLink instance');
        assert.equal(g.links[link.id].id, link.id);
        assert.deepEqual(g.links[link.id]._data, { cached: 42 });
        assert.equal(a.inputs[0].link, null);
        assert.equal(b.inputs[0].link, link.id);
        assert.equal(g.links[link.id].target_id, b.id);
        assert.equal(g.links[link.id].target_slot, 0);
    }
});

cases.push({
    group: 'rewire',
    name: 'rewiring to the same place is a successful no-op',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const a = h.add(g, 'pr/number_sink');
        const link = src.connect(0, a, 0);
        const result = g.reconnectLink(link.id, a.id, 0);
        assertResult(assert, result, true);
        assert.equal(a.inputs[0].link, link.id);
        assert.equal(g.links[link.id].target_id, a.id);
    }
});

cases.push({
    group: 'rewire',
    name: 'all failure modes return a displayable reason and leave everything intact',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const a = h.add(g, 'pr/number_sink');
        const b = h.add(g, 'pr/number_sink');
        const s = h.add(g, 'pr/string_sink');
        const link = src.connect(0, a, 0);

        let r = g.reconnectLink(99999, b.id, 0);
        assert.equal(r.ok, false);
        assert.ok(typeof r.reason === 'string' && r.reason.length > 0);

        r = g.reconnectLink(link.id, 99999, 0);
        assert.equal(r.ok, false);
        assert.ok(r.reason.length > 0);

        r = g.reconnectLink(link.id, b.id, 7);
        assert.equal(r.ok, false);
        assert.ok(r.reason.length > 0);

        //occupied input
        const src2 = h.add(g, 'pr/source');
        assert.ok(src2.connect(0, b, 0));
        r = g.reconnectLink(link.id, b.id, 0);
        assert.equal(r.ok, false);
        assert.ok(r.reason.length > 0);
        assert.equal(b.inputs[0].link, src2.outputs[0].links[0]);
        assert.equal(a.inputs[0].link, link.id, 'original link untouched on reject');

        //incompatible type
        r = g.reconnectLink(link.id, s.id, 0);
        assert.equal(r.ok, false);
        assert.ok(r.reason.indexOf('incompatible') !== -1);
        assert.equal(a.inputs[0].link, link.id);
    }
});

cases.push({
    group: 'rewire',
    name: 'onConnectInput/onConnectOutput vetoes reject without touching the link',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const a = h.add(g, 'pr/number_sink');
        const vetoTarget = h.add(g, 'pr/number_sink');
        const link = src.connect(0, a, 0);
        vetoTarget.onConnectInput = () => false;
        let r = g.reconnectLink(link.id, vetoTarget.id, 0);
        assert.equal(r.ok, false);
        assert.ok(r.reason.length > 0);
        assert.equal(a.inputs[0].link, link.id);
        assert.equal(vetoTarget.inputs[0].link, null);

        const vetoOrigin = h.add(g, 'pr/source');
        const c = h.add(g, 'pr/number_sink');
        const link2 = vetoOrigin.connect(0, c, 0);
        vetoOrigin.onConnectOutput = () => false;
        r = g.reconnectLink(link2.id, a.id, 0);
        assert.equal(r.ok, false);
        assert.ok(r.reason.length > 0);
        assert.equal(c.inputs[0].link, link2.id);
    }
});

cases.push({
    group: 'rewire',
    name: 'callbacks observe the completed topology; failures emit nothing',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const oldTarget = h.add(g, 'pr/number_sink');
        const newTarget = h.add(g, 'pr/number_sink');
        const link = src.connect(0, oldTarget, 0);

        const events = [];
        oldTarget.onConnectionsChange = (type, slot, connected, info) => {
            events.push({
                where: 'old',
                connected,
                targetId: info.target_id,
                targetSlot: info.target_slot
            });
        };
        newTarget.onConnectionsChange = (type, slot, connected, info) => {
            events.push({
                where: 'new',
                connected,
                targetId: info.target_id,
                targetSlot: info.target_slot
            });
        };
        src.onConnectionsChange = (type, slot, connected, info) => {
            events.push({ where: 'origin', connected, targetId: info.target_id });
        };

        assertResult(assert, g.reconnectLink(link.id, newTarget.id, 0), true);
        const oldEvt = events.find((e) => e.where === 'old');
        const newEvt = events.find((e) => e.where === 'new');
        assert.equal(oldEvt.connected, false);
        assert.equal(newEvt.connected, true);
        //when the callback runs, the link already points at the new target
        assert.equal(oldEvt.targetId, newTarget.id);
        assert.equal(newEvt.targetId, newTarget.id);
        assert.equal(newEvt.targetSlot, 0);

        //a failing rewire emits no connection-change callbacks
        events.length = 0;
        const stringSink = h.add(g, 'pr/string_sink');
        const r = g.reconnectLink(link.id, stringSink.id, 0);
        assert.equal(r.ok, false);
        assert.equal(events.length, 0);
    }
});

cases.push({
    group: 'rewire',
    name: 'other fan-out links are never rebuilt and execution order keeps flowing',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const sinkA = h.add(g, 'pr/number_sink');
        const sinkB = h.add(g, 'pr/number_sink');
        const sinkC = h.add(g, 'pr/number_sink');
        const linkA = src.connect(0, sinkA, 0);
        const linkB = src.connect(0, sinkB, 0);
        const objectB = g.links[linkB.id];

        assertResult(assert, g.reconnectLink(linkA.id, sinkC.id, 0), true);
        //the sibling fan-out link keeps its exact identity
        assert.equal(g.links[linkB.id], objectB);
        assert.ok(src.outputs[0].links.indexOf(linkB.id) !== -1);
        assert.equal(sinkB.inputs[0].link, linkB.id);

        g.runStep(1, false);
        assert.equal(sinkB.seen, 7);
        assert.equal(sinkC.seen, 7);
        assert.equal(sinkA.seen, undefined);
    }
});

cases.push({
    group: 'rewire',
    name: 'event and union rewires are rejected with a reason',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        function EventOut() {
            this.addOutput('evt', LiteGraph.EVENT);
        }
        function ActionIn() {
            this.addInput('act', LiteGraph.ACTION);
            this.addInput('act2', LiteGraph.ACTION);
        }
        LiteGraph.registerNodeType('pr/eo2', EventOut);
        LiteGraph.registerNodeType('pr/ai2', ActionIn);
        const eo = h.add(g, 'pr/eo2');
        const ai = h.add(g, 'pr/ai2');
        const link = eo.connect(0, ai, 0);
        const r = g.reconnectLink(link.id, ai.id, 1);
        assert.equal(r.ok, false);
        assert.ok(r.reason.length > 0);
        assert.equal(ai.inputs[0].link, link.id);
    }
});

cases.push({
    group: 'rewire',
    name: 'values still flow after serialize/reconfigure, then rewire again',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const a = h.add(g, 'pr/number_sink');
        const b = h.add(g, 'pr/number_sink');
        const link = src.connect(0, a, 0);
        g.runStep(1, false);
        assert.equal(a.seen, 7);

        const restored = new LGraph();
        restored.configure(realm.parseJSON(JSON.stringify(g.serialize())));
        const rSrc = restored.getNodeById(src.id);
        const rA = restored.getNodeById(a.id);
        const rB = restored.getNodeById(b.id);
        const restoredLinkId = rA.inputs[0].link;
        assert.ok(restored.links[restoredLinkId]);
        restored.runStep(1, false);
        assert.equal(rA.seen, 7);

        const result = restored.reconnectLink(restoredLinkId, rB.id, 0);
        assertResult(assert, result, true);
        assert.equal(rA.inputs[0].link, null);
        assert.equal(rB.inputs[0].link, restoredLinkId);
        restored.runStep(1, false);
        assert.equal(rB.seen, 7);
        assert.equal(rSrc.outputs[0].links.indexOf(restoredLinkId) !== -1, true);
    }
});

/* ============================= canvas group ============================= */

cases.push({
    group: 'canvas',
    name: 'collapsed panel gives every slot its own non-overlapping row',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const box = h.subgraph(g);
        h.input(box.subgraph, 'a', '*');
        h.input(box.subgraph, 'b', 'number');
        h.output(box.subgraph, 'o1', 'number');
        h.output(box.subgraph, 'o2', 'number');
        h.output(box.subgraph, 'o3', 'number');
        box.pos = [100, 200];
        box.collapse();

        const layout = box.getCollapsedPanelLayout();
        assert.equal(layout.rows, 3);
        assert.equal(
            layout.inputRows[1] - layout.inputRows[0],
            LiteGraph.NODE_SLOT_HEIGHT
        );
        assert.equal(
            layout.outputRows[2] - layout.outputRows[0],
            2 * LiteGraph.NODE_SLOT_HEIGHT
        );

        const positions = [];
        for (let i = 0; i < box.inputs.length; ++i) {
            const p = box.getConnectionPos(true, i);
            positions.push(Array.from(p));
            assert.equal(p[0], box.pos[0]);
        }
        for (let i = 0; i < box.outputs.length; ++i) {
            const p = box.getConnectionPos(false, i);
            assert.equal(p[0], box.pos[0] + layout.width);
        }
        //left and right slots of the same row share height
        assert.equal(
            box.getConnectionPos(true, 0)[1],
            box.getConnectionPos(false, 0)[1]
        );
        //same-side slots never coincide
        assert.notEqual(positions[0][1], positions[1][1]);

        //point-at-nth-slot only ever hits the nth real slot
        for (let i = 0; i < box.inputs.length; ++i) {
            const p = box.getConnectionPos(true, i);
            const hit = box.getSlotInPosition(p[0], p[1]);
            assert.equal(hit.slot, i);
        }
        for (let i = 0; i < box.outputs.length; ++i) {
            const p = box.getConnectionPos(false, i);
            const hit = box.getSlotInPosition(p[0], p[1]);
            assert.equal(hit.slot, i);
        }

        //bounding covers title plus every row
        const bb = box.getBounding();
        const bottom = box.pos[1] + layout.rows * layout.slotHeight;
        assert.ok(bb[1] + bb[3] >= bottom - 1);
        assert.ok(bb[1] <= box.pos[1] - layout.titleHeight + 1);
    }
});

cases.push({
    group: 'canvas',
    name: 'drawNode renders every panel port, including unconnected ones',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const box = h.subgraph(g);
        h.input(box.subgraph, 'connected', 'number');
        h.input(box.subgraph, 'loose', 'number');
        assert.ok(src.connect(0, box, box.findInputSlot('connected')));
        box.collapse();

        const { canvas, env } = makeCanvas(realm, g);
        canvas.inner_text_font = '12px Arial';
        canvas.title_text_font = '14px Arial';
        canvas.ds.scale = 1;

        const recorder = () => {
            const calls = [];
            const ctx = new Proxy(
                {
                    measureText: (t) => ({ width: String(t || '').length * 7 }),
                    createLinearGradient: () => ({ addColorStop() {} })
                },
                {
                    get(t, k) {
                        if (k in t) return t[k];
                        return (...args) => calls.push([k, ...args]);
                    },
                    set(t, k, v) {
                        t[k] = v;
                        return true;
                    }
                }
            );
            return { ctx, calls };
        };

        //the real drawNode runs end-to-end on the recording 2D context
        const full = recorder();
        assert.doesNotThrow(() => canvas.drawNode(box, full.ctx));
        const labels = full.calls
            .filter((c) => c[0] === 'fillText')
            .map((c) => c[1]);
        assert.ok(labels.indexOf('connected') !== -1);
        assert.ok(labels.indexOf('loose') !== -1, 'unconnected port must be visible');
        //the title box also draws an arc, so the full pass has at least one per port
        assert.ok(full.calls.filter((c) => c[0] === 'arc').length >= box.inputs.length);

        //the panel renderer itself draws exactly one dot per input slot
        const panel = recorder();
        canvas.drawCollapsedSubgraphPanel(box, panel.ctx);
        assert.equal(
            panel.calls.filter((c) => c[0] === 'arc').length,
            box.inputs.length
        );
        assert.equal(env.canvas.width, 1000);
    }
});

cases.push({
    group: 'canvas',
    name: 'zoom and pan still map the nth visible port to the nth slot',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const box = h.subgraph(g);
        h.input(box.subgraph, 'a', 'number');
        h.input(box.subgraph, 'b', 'number');
        h.input(box.subgraph, 'c', 'number');
        box.pos = [120, 300];
        box.collapse();

        const { canvas } = makeCanvas(realm, g);
        canvas.ds.scale = 2;
        canvas.ds.offset[0] = 15;
        canvas.ds.offset[1] = -25;

        for (let i = 0; i < box.inputs.length; ++i) {
            const graphPos = box.getConnectionPos(true, i);
            //graph -> client transform used by adjustMouseEvent
            const clientX = (graphPos[0] + canvas.ds.offset[0]) * canvas.ds.scale;
            const clientY = (graphPos[1] + canvas.ds.offset[1]) * canvas.ds.scale;
            const e = mouseEvent(clientX, clientY);
            canvas.adjustMouseEvent(e);
            const hit = box.getSlotInPosition(e.canvasX, e.canvasY);
            assert.equal(hit.slot, i);
            assert.equal(canvas.isOverNodeInput(box, e.canvasX, e.canvasY), i);
        }
    }
});

cases.push({
    group: 'canvas',
    name: 'drag keeps the old link until a legal drop commits reconnectLink',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const box = h.subgraph(g);
        h.input(box.subgraph, 'p', '*');
        const numberSink = h.add(g, 'pr/number_sink');
        const stringSink = h.add(g, 'pr/string_sink');
        src.pos = [0, 400];
        box.pos = [200, 400];
        numberSink.pos = [520, 340];
        stringSink.pos = [520, 520];
        const link = src.connect(0, box, box.findInputSlot('p'));
        box.collapse();

        const { canvas } = makeCanvas(realm, g);
        const start = box.getConnectionPos(true, 0);

        //begin the identity-preserving gesture
        canvas.processMouseDown(mouseEvent(start[0], start[1]));
        assert.equal(canvas.reconnect_drag.linkId, link.id);
        assert.ok(canvas.connecting_output);

        //hovering the incompatible sink: old link still present, no highlight
        const sPos = stringSink.getConnectionPos(true, 0);
        canvas.processMouseMove(mouseEvent(sPos[0], sPos[1]));
        assert.equal(g.links[link.id].target_id, box.id);
        assert.equal(box.inputs[0].link, link.id);
        assert.ok(!canvas._highlight_input, 'incompatible target is not highlighted');

        //drop rejected, link preserved with a displayable reason
        canvas.processMouseUp(mouseEvent(sPos[0], sPos[1]));
        assert.equal(canvas.last_reconnect_result.ok, false);
        assert.ok(canvas.last_reconnect_result.reason.length > 0);
        assert.equal(g.links[link.id].target_id, box.id);

        //new gesture onto the legal sink
        canvas.processMouseDown(mouseEvent(start[0], start[1]));
        const nPos = numberSink.getConnectionPos(true, 0);
        canvas.processMouseMove(mouseEvent(nPos[0], nPos[1]));
        assert.ok(canvas._highlight_input, 'compatible target is highlighted');
        assert.equal(g.links[link.id].target_id, box.id, 'link stays until drop');
        canvas.processMouseUp(mouseEvent(nPos[0], nPos[1]));
        assertResult(assert, canvas.last_reconnect_result, true);
        assert.equal(g.links[link.id].target_id, numberSink.id);
        assert.equal(numberSink.inputs[0].link, link.id);
        assert.equal(box.inputs[0].link, null);
    }
});

cases.push({
    group: 'canvas',
    name: 'blank and occupied drops and Escape cancel without breaking the link',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const a = h.add(g, 'pr/number_sink');
        const occupied = h.add(g, 'pr/number_sink');
        const other = h.add(g, 'pr/source');
        src.pos = [0, 300];
        a.pos = [250, 300];
        occupied.pos = [500, 240];
        other.pos = [0, 480];
        const link = src.connect(0, a, 0);
        assert.ok(other.connect(0, occupied, 0));

        const { canvas } = makeCanvas(realm, g);
        const start = a.getConnectionPos(true, 0);

        //blank space
        canvas.processMouseDown(mouseEvent(start[0], start[1]));
        canvas.processMouseMove(mouseEvent(9999, 9999));
        canvas.processMouseUp(mouseEvent(9999, 9999));
        assert.equal(canvas.last_reconnect_result.ok, false);
        assert.ok(canvas.last_reconnect_result.reason.length > 0);
        assert.equal(a.inputs[0].link, link.id);

        //occupied input
        canvas.processMouseDown(mouseEvent(start[0], start[1]));
        const oPos = occupied.getConnectionPos(true, 0);
        canvas.processMouseMove(mouseEvent(oPos[0], oPos[1]));
        canvas.processMouseUp(mouseEvent(oPos[0], oPos[1]));
        assert.equal(canvas.last_reconnect_result.ok, false);
        assert.equal(a.inputs[0].link, link.id);
        assert.notEqual(occupied.inputs[0].link, link.id);

        //Escape
        canvas.processMouseDown(mouseEvent(start[0], start[1]));
        canvas.processKey(keyEvent(27));
        assert.equal(canvas.reconnect_drag, null);
        assert.equal(canvas.connecting_node, null);
        assert.equal(a.inputs[0].link, link.id);
    }
});

cases.push({
    group: 'canvas',
    name: 'interface changes during the drag cancel it; renames do not',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const two = h.add(g, 'pr/two_inputs');
        const spare = h.add(g, 'pr/number_sink');
        src.pos = [0, 300];
        two.pos = [260, 300];
        spare.pos = [560, 300];
        const link = src.connect(0, two, 1);

        const { canvas } = makeCanvas(realm, g);
        const secondPos = two.getConnectionPos(true, 1);

        //deleting a slot renumbers the captured one: gesture must die
        canvas.processMouseDown(mouseEvent(secondPos[0], secondPos[1]));
        assert.ok(canvas.reconnect_drag);
        two.removeInput(0);
        canvas.processMouseMove(mouseEvent(secondPos[0] + 30, secondPos[1]));
        assert.equal(canvas.reconnect_drag, null);
        assert.equal(canvas.connecting_node, null);
        //the core link was retargeted to slot 0 but must not be reinterpreted
        assert.ok(g.links[link.id]);
        assert.equal(g.links[link.id].target_slot, 0);

        //display-name-only change keeps the gesture alive
        const g2 = new LGraph();
        const s2 = h.add(g2, 'pr/source');
        const n2 = h.add(g2, 'pr/number_sink');
        s2.pos = [0, 600];
        n2.pos = [260, 600];
        const link2 = s2.connect(0, n2, 0);
        const built = makeCanvas(realm, g2);
        const canvas2 = built.canvas;
        const p = n2.getConnectionPos(true, 0);
        canvas2.processMouseDown(mouseEvent(p[0], p[1]));
        n2.inputs[0].name = 'renamed_only';
        canvas2.processMouseMove(mouseEvent(p[0] + 20, p[1]));
        assert.ok(canvas2.reconnect_drag);
        assert.equal(g2.links[link2.id].target_id, n2.id);
        canvas2.processKey(keyEvent(27));
        assert.equal(spare.id >= 0, true);
    }
});

cases.push({
    group: 'canvas',
    name: 'serialized and reconfigured collapsed subgraph still hits every port',
    run({ assert, load }) {
        const realm = load();
        const { LiteGraph, LGraph } = realm;
        registerTypes(LiteGraph);
        const h = helpers(LiteGraph, LGraph);

        const g = new LGraph();
        const src = h.add(g, 'pr/source');
        const box = h.subgraph(g);
        h.input(box.subgraph, 'first', 'number');
        h.input(box.subgraph, 'second', 'number');
        src.pos = [0, 300];
        box.pos = [220, 300];
        assert.ok(src.connect(0, box, box.findInputSlot('first')));
        box.collapse();

        const restored = new LGraph();
        restored.configure(realm.parseJSON(JSON.stringify(g.serialize())));
        const rBox = restored.getNodeById(box.id);
        assert.equal(rBox.flags.collapsed, true);
        assert.equal(rBox.inputs.length, 2);

        const { canvas } = makeCanvas(realm, restored);
        canvas.visible_nodes = restored._nodes.slice();
        for (let i = 0; i < rBox.inputs.length; ++i) {
            const p = rBox.getConnectionPos(true, i);
            const hit = rBox.getSlotInPosition(p[0], p[1]);
            assert.equal(hit.slot, i);
            assert.equal(
                canvas.isOverNodeInput(rBox, p[0], p[1]),
                i
            );
        }

        //a full gesture works on the reconfigured graph as well
        const target = (function () {
            const n = LiteGraph.createNode('pr/number_sink');
            n.pos = [620, 300];
            restored.add(n);
            return n;
        })();
        const linkId = rBox.inputs[0].link;
        canvas.visible_nodes = restored._nodes.slice();
        const start = rBox.getConnectionPos(true, 0);
        canvas.processMouseDown(mouseEvent(start[0], start[1]));
        assert.equal(canvas.reconnect_drag.linkId, linkId);
        const tp = target.getConnectionPos(true, 0);
        canvas.processMouseMove(mouseEvent(tp[0], tp[1]));
        canvas.processMouseUp(mouseEvent(tp[0], tp[1]));
        assertResult(assert, canvas.last_reconnect_result, true);
        assert.equal(restored.links[linkId].target_id, target.id);
    }
});

module.exports = cases;
