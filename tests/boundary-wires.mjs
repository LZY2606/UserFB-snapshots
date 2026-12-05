// Boundary wire tests for mxBoundaryWires. Each group receives
// {check, createHost}; check behaves like assert.ok.

function addPort(mx, graph, model, parent, id, x, y) {
  const port = graph.insertVertex(parent, id, id, x, y, 10, 10);
  const g = port.geometry.clone();
  g.relative = true;
  g.offset = new mx.mxPoint(-5, -5);
  model.setGeometry(port, g);
  return port;
}

function pt(mx, x, y) { return new mx.mxPoint(x, y); }

// O(40,40,620,420) with A(60,60,200,380), B(440,60,200,380) and an
// unrelated container U(300,300,60,60) inside. p in A, q in B, edge
// from p to q. p center = (160,250), q center = (540,250).
function makeWorld(mx, graph, model) {
  const layer = graph.getDefaultParent();
  const world = {layer};
  model.beginUpdate();
  try {
    world.O = graph.insertVertex(layer, 'O', 'O', 40, 40, 620, 420);
    world.A = graph.insertVertex(world.O, 'A', 'A', 20, 20, 200, 380);
    world.B = graph.insertVertex(world.O, 'B', 'B', 400, 20, 200, 380);
    world.U = graph.insertVertex(world.O, 'U', 'U', 260, 260, 60, 60);
    world.p = addPort(mx, graph, model, world.A, 'p', 0.5, 0.5);
    world.q = addPort(mx, graph, model, world.B, 'q', 0.5, 0.5);
    world.edge = graph.insertEdge(layer, 'edge', 'edge', world.A, world.B);
    graph.connectCell(world.edge, world.p, true);
    graph.connectCell(world.edge, world.q, false);
  } finally { model.endUpdate(); }
  world.route = [pt(mx, 160, 250), pt(mx, 160, 150), pt(mx, 500, 150), pt(mx, 500, 250), pt(mx, 540, 250)];
  // Port position in O that puts the center at (380,420): outside A, B and U
  world.reattach = {x: (380 - 40) / 620, y: (420 - 40) / 420};
  world.reattachRoute = [pt(mx, 380, 420), pt(mx, 380, 150), pt(mx, 500, 150), pt(mx, 500, 250), pt(mx, 540, 250)];
  return world;
}

function setup(createHost) {
  const host = createHost();
  const {mx} = host;
  const graph = new mx.mxGraph();
  graph.isPort = cell => !!(cell && cell.vertex && cell.geometry && cell.geometry.relative);
  const model = graph.getModel();
  const undo = new mx.mxUndoManager();
  model.addListener(mx.mxEvent.UNDO, (s, e) => undo.undoableEditHappened(e.getProperty('edit')));
  const world = makeWorld(mx, graph, model);
  undo.clear();
  const wires = new mx.mxBoundaryWires(graph);
  return {host, mx, graph, model, undo, wires, ...world};
}

function polylineOf(segments) {
  const out = [];
  for (const s of segments) {
    for (const p of s.points) {
      const last = out[out.length - 1];
      if (!last || last.x != p.x || last.y != p.y) out.push(p);
    }
  }
  return out;
}

function coords(points) { return points.map(p => [p.x, p.y]); }

// Compares two polylines as paths: points that only subdivide a straight
// run (eg. crossing points where the route was split) are ignored.
function simplify(points) {
  const dir = (a, b) => Math.sign(b.x - a.x) + ',' + Math.sign(b.y - a.y);
  const out = [points[0]];
  for (let i = 1; i < points.length - 1; i++) {
    if (dir(out[out.length - 1], points[i]) != dir(points[i], points[i + 1])) out.push(points[i]);
  }
  out.push(points[points.length - 1]);
  return out;
}

function pathEquals(a, b) {
  return JSON.stringify(coords(simplify(a))) == JSON.stringify(coords(simplify(b)));
}

function snapshot(info) {
  return JSON.stringify({
    crossings: info.crossings.map(c => [c.container.id, c.direction, c.x, c.y]),
    segments: info.segments.map(s => [s.parent.id, coords(s.points)])
  });
}

const crossings = {
  name: 'crossings',
  run({check, createHost}) {
    const w = setup(createHost);
    try {
      const {mx, model, graph, wires, edge, A, B, O, route} = w;
      wires.add(edge, route);
      const info = wires.inspect(edge);

      check(info.crossings.length == 2, 'two crossings expected');
      check(info.crossings[0].container == A && info.crossings[0].direction == 'out', 'A:out first');
      check(info.crossings[0].x == 260 && info.crossings[0].y == 150, 'A exit at (260,150)');
      check(info.crossings[1].container == B && info.crossings[1].direction == 'in', 'B:in second');
      check(info.crossings[1].x == 440 && info.crossings[1].y == 150, 'B entry at (440,150)');
      check(info.crossings[0].cell.geometry.relative === true, 'relay is relative');
      check(model.getParent(info.crossings[0].cell) == A, 'relay parented on A');

      check(info.segments.length == 3, 'three segments expected');
      check(info.segments[0].parent == A && info.segments[1].parent == O && info.segments[2].parent == B,
        'segment owners A,O,B');
      check(pathEquals(polylineOf(info.segments), route),
        'world polyline restores input route');

      // Original edge untouched in identity, hidden in display
      check(edge.id == 'edge' && edge.value == 'edge', 'logical edge id and value kept');
      check(model.isVisible(edge) === false, 'logical edge hidden');

      // Relay endpoints participate in the real view terminal computation
      graph.view.setRendering(false);
      graph.view.validate();
      const seg0 = info.segments[0].cell;
      const state0 = graph.view.getState(seg0);
      check(state0 != null, 'segment state exists');
      const termPort = graph.view.getTerminalPort(state0, graph.view.getState(A), false);
      check(termPort != null && termPort.cell == info.crossings[0].cell,
        'view resolves segment target port to the relay');
      const relayState = graph.view.getState(info.crossings[0].cell);
      check(relayState.getCenterX() == 260 && relayState.getCenterY() == 150,
        'relay state centered on the crossing');
      const absPts = state0.absolutePoints;
      const absEnd = absPts[absPts.length - 1];
      check(absEnd.x >= relayState.x - 1e-9 && absEnd.x <= relayState.x + relayState.width + 1e-9 &&
        absEnd.y >= relayState.y - 1e-9 && absEnd.y <= relayState.y + relayState.height + 1e-9,
        'segment endpoint is computed on the relay shape');

      // Ordinary edges are not affected
      const v1 = graph.insertVertex(A, 'v1', 'v1', 10, 10, 20, 20);
      const v2 = graph.insertVertex(B, 'v2', 'v2', 10, 10, 20, 20);
      const plain = graph.insertEdge(w.layer, 'plain', '', v1, v2);
      check(wires.inspect(plain) == null, 'ordinary edge not boundary enabled');
      check(model.isVisible(plain), 'ordinary edge stays visible');

      // A second add on the same edge is rejected
      let msg = '';
      try { wires.add(edge, route); } catch (e) { msg = e.constructor.name; }
      check(msg == 'TypeError', 'double add rejected');

      // Derived segment parents are exempt from the terminal LCA rule
      model.beginUpdate();
      try { model.add(w.layer, A); } finally { model.endUpdate(); }
      check(model.getParent(info.segments[0].cell) == A &&
        model.getParent(info.segments[1].cell) == O &&
        model.getParent(info.segments[2].cell) == B,
        'segment parents survive updateEdgeParent of moved containers');
      model.beginUpdate();
      try { model.add(O, A); } finally { model.endUpdate(); }
      check(model.getParent(info.segments[0].cell) == A, 'segment parents stay after move back');
    } finally { w.host.close(); }

    // Rejections: unrelated container, along-boundary, non-orthogonal, graze
    const r = setup(createHost);
    try {
      const {mx, wires, edge, route} = r;
      let msg = '';
      const throughU = [pt(mx, 160, 250), pt(mx, 160, 330), pt(mx, 500, 330), pt(mx, 500, 250), pt(mx, 540, 250)];
      try { wires.add(edge, throughU); } catch (e) { msg = e.constructor.name; }
      check(msg == 'TypeError', 'route through unrelated container rejected');
      check(wires.inspect(edge) == null, 'rejected add leaves edge untouched');

      // Vertical run at x=260 follows A's right edge after touching it
      const along = [pt(mx, 160, 250), pt(mx, 260, 250), pt(mx, 260, 150), pt(mx, 540, 150)];
      msg = '';
      try { wires.add(edge, along); } catch (e) { msg = e.constructor.name; }
      check(msg == 'TypeError', 'route along container boundary rejected');

      const diag = [pt(mx, 160, 250), pt(mx, 300, 200), pt(mx, 540, 200)];
      msg = '';
      try { wires.add(edge, diag); } catch (e) { msg = e.constructor.name; }
      check(msg == 'TypeError', 'non-orthogonal route rejected');

      // y=60 is the top edge of both A and B
      const graze = [pt(mx, 160, 250), pt(mx, 160, 60), pt(mx, 540, 60), pt(mx, 540, 250)];
      msg = '';
      try { wires.add(edge, graze); } catch (e) { msg = e.constructor.name; }
      check(msg == 'TypeError', 'route grazing container top edge rejected');

      // Repeatedly leaving and re-entering the same container is rejected
      const teeter = [pt(mx, 160, 250), pt(mx, 160, 150), pt(mx, 300, 150), pt(mx, 300, 100),
        pt(mx, 200, 100), pt(mx, 200, 150), pt(mx, 500, 150), pt(mx, 500, 250), pt(mx, 540, 250)];
      msg = '';
      try { wires.add(edge, teeter); } catch (e) { msg = e.constructor.name; }
      check(msg == 'TypeError', 'route repeatedly crossing the same container rejected');

      // Endpoint must be the port center
      const off = route.slice();
      off[0] = pt(mx, 161, 250);
      msg = '';
      try { wires.add(edge, off); } catch (e) { msg = e.constructor.name; }
      check(msg == 'TypeError', 'route not starting at the port center rejected');
    } finally { r.host.close(); }

    // Same-container ports produce an empty crossing path
    const s = setup(createHost);
    try {
      const {mx, model, graph, wires, A} = s;
      let p1, p2, local;
      model.beginUpdate();
      try {
        p1 = addPort(mx, graph, model, A, 'p1', 0.2, 0.2);
        p2 = addPort(mx, graph, model, A, 'p2', 0.8, 0.2);
        local = graph.insertEdge(s.layer, 'local', 'local', A, A);
        graph.connectCell(local, p1, true);
        graph.connectCell(local, p2, false);
      } finally { model.endUpdate(); }
      // centers: A world (60,60): p1=(100,136), p2=(220,136)
      wires.add(local, [pt(mx, 100, 136), pt(mx, 160, 136), pt(mx, 220, 136)]);
      const info = wires.inspect(local);
      check(info.crossings.length == 0, 'same-container path is empty');
      check(info.segments.length == 1 && info.segments[0].parent == A,
        'single segment owned by the common container');
      check(JSON.stringify(coords(info.segments[0].points)) == JSON.stringify([[100, 136], [160, 136], [220, 136]]),
        'local segment keeps all waypoints');
    } finally { s.host.close(); }

    // A waypoint exactly on a boundary is a valid crossing point
    const v = setup(createHost);
    try {
      const {mx, wires, edge, A} = v;
      const route = [pt(mx, 160, 250), pt(mx, 160, 150), pt(mx, 260, 150),
        pt(mx, 500, 150), pt(mx, 500, 250), pt(mx, 540, 250)];
      wires.add(edge, route);
      const info = wires.inspect(edge);
      check(info.crossings.length == 2 && info.crossings[0].container == A,
        'waypoint on the boundary counts as the crossing');
      check(info.crossings[0].x == 260 && info.crossings[0].y == 150,
        'relay placed exactly on the boundary waypoint');
      check(pathEquals(polylineOf(info.segments), route), 'waypoint route restored');
    } finally { v.host.close(); }

    // Containers directly on the default layer: the outer interval lives
    // in the default layer
    const l = setup(createHost);
    try {
      const {mx, model, graph, wires} = l;
      let A2, B2, p2, q2, e2;
      model.beginUpdate();
      try {
        A2 = graph.insertVertex(l.layer, 'A2', 'A2', 60, 500, 200, 380);
        B2 = graph.insertVertex(l.layer, 'B2', 'B2', 440, 500, 200, 380);
        p2 = addPort(mx, graph, model, A2, 'p2', 0.5, 0.5);
        q2 = addPort(mx, graph, model, B2, 'q2', 0.5, 0.5);
        e2 = graph.insertEdge(l.layer, 'e2', 'e2', A2, B2);
        graph.connectCell(e2, p2, true);
        graph.connectCell(e2, q2, false);
      } finally { model.endUpdate(); }
      // centers (160,690) and (540,690)
      wires.add(e2, [pt(mx, 160, 690), pt(mx, 160, 650), pt(mx, 500, 650), pt(mx, 500, 690), pt(mx, 540, 690)]);
      const info = wires.inspect(e2);
      check(info.crossings.length == 2, 'crossings without an outer container');
      check(info.segments.length == 3 && info.segments[1].parent == l.layer,
        'outer interval stored in the default layer');
    } finally { l.host.close(); }

    // Three-level nesting and a single segment crossing multiple boundaries
    const t = setup(createHost);
    try {
      const {mx, model, graph, wires, A, B} = t;
      let A1, p3, deep;
      model.beginUpdate();
      try {
        A1 = graph.insertVertex(A, 'A1', 'A1', 20, 20, 120, 120); // world 80,80,120,120
        p3 = addPort(mx, graph, model, A1, 'p3', 0.5, 0.5);
        deep = graph.insertEdge(t.layer, 'deep', 'deep', A1, B);
        graph.connectCell(deep, p3, true);
        graph.connectCell(deep, t.q, false);
      } finally { model.endUpdate(); }
      // p3 center (140,140); one horizontal run crosses A1, A and B borders
      wires.add(deep, [pt(mx, 140, 140), pt(mx, 500, 140), pt(mx, 500, 250), pt(mx, 540, 250)]);
      const info = wires.inspect(deep);
      check(info.crossings.length == 3, 'three crossings for three-level nesting');
      check(info.crossings[0].container == A1 && info.crossings[0].direction == 'out', 'A1:out first');
      check(info.crossings[1].container == A && info.crossings[1].direction == 'out', 'A:out second');
      check(info.crossings[2].container == B && info.crossings[2].direction == 'in', 'B:in third');
      check(info.crossings[0].x == 200 && info.crossings[0].y == 140 &&
        info.crossings[1].x == 260 && info.crossings[1].y == 140 &&
        info.crossings[2].x == 440 && info.crossings[2].y == 140,
        'single segment crosses multiple boundaries in order');
      check(info.segments.length == 4, 'four segments for three crossings');
      check(info.segments[0].parent == A1 && info.segments[1].parent == A &&
        info.segments[2].parent == t.O && info.segments[3].parent == B,
        'segment owners follow the nesting chain');
    } finally { t.host.close(); }
  }
};

const projection = {
  name: 'projection',
  run({check, createHost}) {
    const w = setup(createHost);
    try {
      const {mx, model, graph, wires, edge, A, route} = w;
      wires.add(edge, route);
      const info = wires.inspect(edge);

      // Segment geometry is stored container-local and restores exactly
      const segA = info.segments[0].cell;
      const originA = model.getOrigin(A);
      check(segA.geometry.points.length == 1, 'A segment stores one interior waypoint');
      check(segA.geometry.points[0].x == 160 - originA.x && segA.geometry.points[0].y == 150 - originA.y,
        'waypoint stored relative to the owning container');
      check(originA.x + segA.geometry.points[0].x == 160 && originA.y + segA.geometry.points[0].y == 150,
        'local waypoint restores the world coordinate');

      const relay = info.crossings[0].cell;
      check(relay.geometry.relative === true, 'relay geometry relative');
      check(relay.geometry.x == (260 - 60) / 200 && relay.geometry.y == (150 - 60) / 380,
        'relay positioned at the exact relative crossing');
      check(relay.geometry.offset.x == -5 && relay.geometry.offset.y == -5, 'relay centered via offset');

      // Zoom and pan do not change model-coordinate results
      const before = snapshot(wires.inspect(edge));
      graph.view.setRendering(false);
      graph.view.setScale(2.5);
      graph.view.setTranslate(17, 23);
      graph.view.validate();
      const after = snapshot(wires.inspect(edge));
      check(before == after, 'inspect is invariant under zoom and pan');
      const relayState = graph.view.getState(relay);
      check(Math.abs(relayState.getCenterX() - 2.5 * (260 + 17)) < 1e-9 &&
        Math.abs(relayState.getCenterY() - 2.5 * (150 + 23)) < 1e-9,
        'view state reflects scale and translate around the same model point');

      // The stored logical route survives in model coordinates as well
      check(JSON.stringify(coords(wires.getRoute(edge))) == JSON.stringify(coords(route)),
        'logical edge stores the world route');
    } finally { w.host.close(); }

    // The logical route is stored relative to the edge's own parent
    const e = setup(createHost);
    try {
      const {mx, model, graph, wires, A, B, O} = e;
      let pO, qO, eO;
      model.beginUpdate();
      try {
        pO = addPort(mx, graph, model, A, 'pO', 0.5, 0.8);
        qO = addPort(mx, graph, model, B, 'qO', 0.5, 0.8);
        eO = graph.insertEdge(O, 'eO', 'eO', A, B);
        graph.connectCell(eO, pO, true);
        graph.connectCell(eO, qO, false);
      } finally { model.endUpdate(); }
      // centers (160,364) and (540,364)
      const route = [pt(mx, 160, 364), pt(mx, 160, 200), pt(mx, 500, 200), pt(mx, 500, 364), pt(mx, 540, 364)];
      wires.add(eO, route);
      check(model.getParent(eO) == O, 'logical edge keeps its parent');
      check(eO.geometry.points[0].x == 160 - 40 && eO.geometry.points[0].y == 364 - 40,
        'route stored relative to the edge parent origin');
      check(JSON.stringify(coords(wires.getRoute(eO))) == JSON.stringify(coords(route)),
        'stored route converts back to world coordinates');
      const info = wires.inspect(eO);
      check(info.crossings.length == 2 && pathEquals(polylineOf(info.segments), route),
        'edge inside a container is segmented normally');
    } finally { e.host.close(); }

    // Interval waypoints are preserved per segment in order
    const r = setup(createHost);
    try {
      const {mx, wires, edge} = r;
      const route = [pt(mx, 160, 250), pt(mx, 160, 200), pt(mx, 200, 200), pt(mx, 200, 150),
        pt(mx, 400, 150), pt(mx, 400, 180), pt(mx, 500, 180), pt(mx, 500, 250), pt(mx, 540, 250)];
      wires.add(edge, route);
      const info = wires.inspect(edge);
      check(pathEquals(polylineOf(info.segments), route),
        'all interior waypoints survive the split');
      check(info.segments[1].points.length == 4, 'O interval keeps its two waypoints plus endpoints');
      check(info.segments[1].cell.geometry.points.length == 2,
        'O segment stores exactly its interior waypoints');
    } finally { r.host.close(); }
  }
};

const transfer = {
  name: 'transfer',
  run({check, createHost}) {
    // The A/O/B re-attach from the specification
    const w = setup(createHost);
    try {
      const {mx, model, wires, edge, A, B, O, p, route, reattach, reattachRoute} = w;
      wires.add(edge, route);
      const before = wires.inspect(edge);
      const relayB = before.crossings[1].cell;
      const segB = before.segments[2].cell;

      // Move p into O (center (380,420)) and route through the old B entry
      const ok = wires.transfer([{port: p, parent: O, x: reattach.x, y: reattach.y}],
        [{edge, points: reattachRoute}]);
      check(ok === true, 'transfer reports a change');

      const after = wires.inspect(edge);
      check(after.crossings.length == 1 && after.crossings[0].container == B &&
        after.crossings[0].direction == 'in', 'only B:in remains');
      check(after.crossings[0].cell == relayB, 'B relay object reused');
      check(after.segments.length == 2, 'two segments after re-attach');
      check(after.segments[1].cell == segB, 'B inner segment object reused');
      check(model.getCell(before.crossings[0].cell.id) == null, 'A relay removed');
      check(after.segments[0].parent == O && after.segments[1].parent == B, 'segment owners O,B');
      check(model.getTerminal(edge, true) == O, 'logical terminal follows the port parent');
      check(pathEquals(polylineOf(after.segments), reattachRoute),
        'new world route restored');
    } finally { w.host.close(); }

    // Validation failures leave everything untouched
    const r = setup(createHost);
    try {
      const {mx, model, graph, wires, edge, A, O, p, route} = r;
      wires.add(edge, route);
      graph.setSelectionCell(A);
      const relayCount = () => {
        let n = 0;
        const count = cell => {
          for (let i = 0; i < model.getChildCount(cell); i++) {
            const c = model.getChildAt(cell, i);
            if (mx.mxBoundaryWires.getBoundaryMarker(c) == 'relay') n++;
            count(c);
          }
        };
        count(model.getRoot());
        return n;
      };
      const relaysBefore = relayCount();
      const relayCell = wires.inspect(edge).crossings[0].cell;
      const fails = [
        // missing route for the affected edge
        () => wires.transfer([{port: p, parent: O, x: 0.5, y: 0.9}], []),
        // duplicate port
        () => wires.transfer([{port: p, parent: O, x: 0.5, y: 0.9}, {port: p, parent: O, x: 0.5, y: 0.9}],
          [{edge, points: route}]),
        // illegal parent (the port itself)
        () => wires.transfer([{port: p, parent: p, x: 0.5, y: 0.9}], [{edge, points: route}]),
        // illegal parent (another port)
        () => wires.transfer([{port: p, parent: r.q, x: 0.5, y: 0.9}], [{edge, points: route}]),
        // derived relay ports cannot be moved
        () => wires.transfer([{port: relayCell, parent: O, x: 0.5, y: 0.5}], []),
        // duplicate edge
        () => wires.transfer([], [{edge, points: route}, {edge, points: route}]),
        // route for an edge that is not boundary enabled
        () => wires.transfer([], [{edge: A, points: route}]),
      ];
      for (const fn of fails) {
        let msg = '';
        try { fn(); } catch (e) { msg = e.constructor.name; }
        check(msg == 'TypeError', 'invalid transfer rejected: ' + msg);
      }
      check(relayCount() == relaysBefore, 'failed transfers keep derived cells');
      check(model.getParent(p) == A, 'failed transfers keep port ownership');
      check(graph.getSelectionCell() == A, 'failed transfers keep the selection');
      check(JSON.stringify(coords(wires.getRoute(edge))) == JSON.stringify(coords(route)),
        'failed transfers keep the stored route');

      // Orthogonal route that enters the unrelated container U first
      const bad = [pt(mx, 160, 250), pt(mx, 160, 330), pt(mx, 500, 330), pt(mx, 500, 250), pt(mx, 540, 250)];
      let msg = '';
      try { wires.transfer([], [{edge, points: bad}]); } catch (e) { msg = e.constructor.name; }
      check(msg == 'TypeError', 'orthogonal route through unrelated container rejected');

      // No-change transfer returns false and adds no history
      const editsBefore = r.undo.history.length;
      check(wires.transfer([], [{edge, points: route}]) === false, 'unchanged route returns false');
      check(wires.transfer([], []) === false, 'empty transfer returns false');
      check(wires.transfer([{port: p, parent: A, x: 0.5, y: 0.5}], [{edge, points: route}]) === false,
        'ineffective move returns false');
      check(r.undo.history.length == editsBefore, 'no-change transfer adds no history');
    } finally { r.host.close(); }

    // Moving the target into the common ancestor leaves only A:out
    const u = setup(createHost);
    try {
      const {mx, model, wires, edge, A, O, q, route, reattach} = u;
      wires.add(edge, route);
      const before = wires.inspect(edge);
      const qRoute = [pt(mx, 160, 250), pt(mx, 160, 150), pt(mx, 380, 150), pt(mx, 380, 420)];
      const ok = wires.transfer([{port: q, parent: O, x: reattach.x, y: reattach.y}],
        [{edge, points: qRoute}]);
      check(ok === true, 'target-side migration applied');
      const after = wires.inspect(edge);
      check(after.crossings.length == 1 && after.crossings[0].container == A &&
        after.crossings[0].direction == 'out', 'only A:out remains');
      check(after.crossings[0].cell == before.crossings[0].cell, 'A relay reused');
      check(after.segments.length == 2 && after.segments[0].parent == A &&
        after.segments[1].parent == O, 'segments collapse to A,O');
      check(model.getTerminal(edge, false) == O, 'target terminal follows the port');
    } finally { u.host.close(); }

    // Both ends migrate together; relay coordinates update under a kept key
    const s = setup(createHost);
    try {
      const {mx, wires, edge, A, B, p, q, route} = s;
      wires.add(edge, route);
      const before = wires.inspect(edge);
      const relayA = before.crossings[0].cell;

      // Move p within A (center (160,300)) and q within B (center (540,300));
      // the route exits A lower, so the A:out relay keeps its key but moves.
      const pnx = (160 - 60) / 200, pny = (300 - 60) / 380;
      const qnx = (540 - 440) / 200, qny = (300 - 60) / 380;
      const newRoute = [pt(mx, 160, 300), pt(mx, 160, 200), pt(mx, 500, 200), pt(mx, 500, 300), pt(mx, 540, 300)];
      const ok = wires.transfer(
        [{port: p, parent: A, x: pnx, y: pny}, {port: q, parent: B, x: qnx, y: qny}],
        [{edge, points: newRoute}]);
      check(ok === true, 'double-end migration applied');
      const after = wires.inspect(edge);
      check(after.crossings.length == 2, 'both crossings kept');
      check(after.crossings[0].cell == relayA, 'A relay reused across the move');
      check(after.crossings[0].y == 200 && after.crossings[1].y == 200,
        'relay coordinates follow the new route');
      check(after.segments[0].cell == before.segments[0].cell &&
        after.segments[1].cell == before.segments[1].cell &&
        after.segments[2].cell == before.segments[2].cell, 'all segments reused by key');
      check(pathEquals(polylineOf(after.segments), newRoute),
        'double-migrated route restored');
    } finally { s.host.close(); }
  }
};

const history = {
  name: 'history',
  run({check, createHost}) {
    const w = setup(createHost);
    try {
      const {mx, model, undo, wires, edge, A, O, p, route, reattach, reattachRoute} = w;
      let changes = 0;
      model.addListener(mx.mxEvent.CHANGE, () => changes++);

      wires.add(edge, route);
      check(undo.history.length == 1, 'add is a single undo record');
      check(changes > 0, 'add fires model changes');
      const added = wires.inspect(edge);
      check(added.crossings.length == 2, 'added state visible to listeners');

      undo.undo();
      check(wires.inspect(edge) == null, 'undo of add removes the boundary wire');
      check(model.isVisible(edge) === true, 'undo restores logical edge visibility');
      check(model.getParent(p) == A, 'undo keeps logical ports');
      undo.redo();
      check(wires.inspect(edge).crossings.length == 2, 'redo restores relays and segments');
      check(wires.inspect(edge).crossings[0].cell == added.crossings[0].cell,
        'redo restores the same cell objects');

      // A valid transfer is exactly one more record and undoes completely
      wires.transfer([{port: p, parent: O, x: reattach.x, y: reattach.y}],
        [{edge, points: reattachRoute}]);
      check(undo.history.length == 2, 'transfer is a single undo record');
      check(wires.inspect(edge).crossings.length == 1, 'transfer applied');
      undo.undo();
      const back = wires.inspect(edge);
      check(back.crossings.length == 2 && model.getParent(p) == A,
        'undo of transfer restores ports and relays');
      check(pathEquals(polylineOf(back.segments), route),
        'undo of transfer restores the source route');
      undo.redo();
      check(wires.inspect(edge).crossings.length == 1, 'redo of transfer reapplies');

      // CHANGE listeners observe the complete state of the edit
      let lastSeen = null;
      model.addListener(mx.mxEvent.CHANGE, () => { lastSeen = wires.inspect(edge); });
      undo.undo();
      check(lastSeen != null && lastSeen.crossings.length == 2,
        'CHANGE listeners see the complete reverted state');
      undo.redo();

      // A failed transfer must keep the existing redo stack
      undo.undo();
      let msg = '';
      try { wires.transfer([{port: p, parent: O, x: 0.5, y: 0.9}], []); } catch (e) { msg = e.constructor.name; }
      check(msg == 'TypeError', 'invalid transfer still rejected');
      undo.redo();
      check(wires.inspect(edge).crossings.length == 1, 'redo survives a failed transfer');
    } finally { w.host.close(); }

    // Codec persistence: save, decode, restore, keep transferring and undoing
    const c = setup(createHost);
    try {
      const {mx, model, wires, edge, route, reattach, reattachRoute} = c;
      wires.add(edge, route);
      const before = wires.inspect(edge);
      const relayIds = before.crossings.map(x => x.cell.id);
      const segIds = before.segments.map(x => x.cell.id);

      const xml = new mx.mxCodec().encode(model);
      const text = mx.mxUtils.getXml(xml);
      check(/boundaryWire=relay/.test(text) && /boundaryWire=segment/.test(text),
        'identity relations are encoded with the model');

      const doc = mx.mxUtils.parseXml(text);
      const model2 = new mx.mxGraphModel();
      new mx.mxCodec(doc).decode(doc.documentElement, model2);
      const graph2 = new mx.mxGraph(null, model2);
      const undo2 = new mx.mxUndoManager();
      model2.addListener(mx.mxEvent.UNDO, (s, e) => undo2.undoableEditHappened(e.getProperty('edit')));
      const wires2 = new mx.mxBoundaryWires(graph2);
      const historyBefore = undo2.history.length;
      wires2.restore();
      check(undo2.history.length == historyBefore, 'restore adds no history');

      const edge2 = model2.getCell('edge');
      const info = wires2.inspect(edge2);
      check(info != null && info.crossings.length == 2 && info.segments.length == 3,
        'restore rebuilds the associations');
      check(JSON.stringify(info.crossings.map(x => x.cell.id)) == JSON.stringify(relayIds),
        'relays keep their IDs across decode');
      check(JSON.stringify(info.segments.map(x => x.cell.id)) == JSON.stringify(segIds),
        'segments keep their IDs across decode');
      check(pathEquals(polylineOf(info.segments), route),
        'restored world route matches after decode');
      check(JSON.stringify(coords(wires2.getRoute(edge2))) == JSON.stringify(coords(route)),
        'logical route survives the codec round-trip');
      check(model2.isVisible(edge2) === false, 'logical edge stays hidden after decode');

      // The restored instance keeps working: transfer and undo
      const p2 = model2.getCell('p');
      const O2 = model2.getCell('O');
      check(wires2.transfer([{port: p2, parent: O2, x: reattach.x, y: reattach.y}],
        [{edge: edge2, points: reattachRoute}]) === true, 'transfer works after restore');
      check(wires2.inspect(edge2).crossings.length == 1, 'restored transfer updates crossings');
      check(wires2.inspect(edge2).crossings[0].cell.id == relayIds[1],
        'restored transfer reuses relays by key');
      undo2.undo();
      check(wires2.inspect(edge2).crossings.length == 2, 'undo works after restore');
    } finally { c.host.close(); }
  }
};

export const cases = [crossings, projection, transfer, history];
