# folds

Rigid-panel folding sessions for `geom3`.

## `createPanelFold(source, { root, hinges })`

Treats every convex polygon of the source `geom3` as a single zero-thickness
rigid panel. A panel may only move by one proper SE(3) transform (an orthogonal
rotation with determinant +1 plus a translation); panels are never stretched,
sheared or scaled to make a fold close.

### Hinges and the hinge axis

Each hinge is `{ a, b, edgeA, edgeB }`, where `edgeA`/`edgeB` are the starting
corner indices of a directed edge on panels `a` and `b`. The two endpoints of
the `a` edge must coincide with the end/start of the `b` edge respectively, and
the edge must have non-zero length. A panel edge can carry at most one hinge and
a panel cannot hinge to itself.

The hinge axis is the directed edge of panel `a`, from its start corner to its
end corner, and it **rides along with panel `a`'s rigid transform**. The signed
dihedral angle is

```
atan2(axis · (n_a × n_b), n_a · n_b)
```

with `n_a`, `n_b` the unit normals of the two panels in their stored winding.
The sign is therefore meaningful and is never replaced by an absolute value.
Both shared endpoints are hard closure constraints: unlisted contacting edges
do not become hinges.

### Root panel

`root` is the index of the panel held fixed. Its transform stays the identity
for the whole session; every other panel is solved relative to it. The hinge
graph must connect every panel to the root.

### Driven angles and the regular solution path

`advance(targets, options)` moves the session along a linear path of the driven
(absolute) hinge angles. Angles not listed in `targets` are free and take the
values dictated by the mechanism. Driven angles are hard constraints:
- they must lie strictly inside `(-π + 0.05, π - 0.05)`, away from the `±π`
  branch cut of `atan2`;
- the path must stay away from mechanism rank changes (singularities);
- conflicting driven angles that no closed geometry can satisfy are reported as
  failure, never as a least-squares "soft" fit.

The session uses tangent prediction followed by damped-Newton correction,
starting each segment from the last successfully committed pose and continuing
on the same local solution branch. It never independently re-solves and jumps to
another assembly branch. Each accepted continuation sub-step changes every
hinge angle by at most `maxAngleStep`. When the iteration or step budget is
exhausted, or the target is unreachable, `advance` returns `{ ok: false }` and
publishes nothing: the geometry, transforms, angles, version and the committed
diagnostics remain at the previous success, from which a later legal target can
continue.

Physical dynamics, self-collision, panel thickness, singular starting points and
paths crossing a branch cut are out of scope.

## Files

- `createPanelFold.js` — input validation, lazy-transform materialization and
  the public session.
- `rigidPanelState.js` — the persistent `RigidPanelState` solver reused by a
  session (closure/angle residuals, tangent predictor, Newton correction).
- `index.js` — re-exports `createPanelFold` and `RigidPanelState`.
