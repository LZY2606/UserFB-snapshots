'use strict'

const RigidPanelState = require('./rigidPanelState')

/**
 * Create a closed-loop rigid panel folding session for a JSCAD geom3.
 *
 * Each source polygon is treated as one zero-thickness rigid panel.  The
 * `hinges` list names the shared directed edges (`{a, b, edgeA, edgeB}`);
 * panel `root` stays fixed.  Driven hinge angles are absolute signed
 * dihedral angles in the convention documented in
 * `task_support/panel_api.md` (and `./README.md`).
 *
 * The returned session is a thin facade over one persistent
 * {@link RigidPanelState} instance, which is also returned by `solver()` and
 * reused by every `advance()` call.
 *
 * @param {object} source - a geom3-like object (polygons, optional lazy transforms, color)
 * @param {object} options - `{ root: number, hinges: Array<{a,b,edgeA,edgeB}> }`
 * @returns {object} the fold session
 * @alias module:modeling/operations/folds/createPanelFold
 */
const createPanelFold = (source, options) => {
  const state = new RigidPanelState(source, options)

  return {
    version: () => state.version,
    geometry: () => state.geometry(),
    panelTransforms: () => state.panelTransforms(),
    angles: () => state.angles(),
    solver: () => state,
    advance: (targets, advanceOptions) => state.advance(targets, advanceOptions)
  }
}

module.exports = createPanelFold
