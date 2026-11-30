/**
 * Rigid panel folding operations.
 *
 * @module modeling/operations/folds
 * @example
 * const { folds } = require('@jscad/modeling')
 * const session = folds.createPanelFold(geometry, { root: 0, hinges })
 */
module.exports = {
  createPanelFold: require('./createPanelFold'),
  RigidPanelState: require('./rigidPanelState')
}
