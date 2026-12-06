import morphAttrs from './morphAttrs';
import morphdomFactory from './morphdom';
import {
  captureSelection,
  restoreSelection,
  mapOffsetThroughText,
  collectBlock,
  pointToBlockOffset,
  resolveBlockPoint,
  indexKeyedElements
} from './selection';

var morphdom = morphdomFactory(morphAttrs);

export default morphdom;

// Supporting primitives for the optional preserveSelection mode (used by the
// browser demo's diagnostics and available to integrators who want to build
// their own snapshot/restore orchestration).
export {
  captureSelection,
  restoreSelection,
  mapOffsetThroughText,
  collectBlock,
  pointToBlockOffset,
  resolveBlockPoint,
  indexKeyedElements
};
