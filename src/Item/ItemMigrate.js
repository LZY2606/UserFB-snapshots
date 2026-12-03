/**
 * Copyright (c) 2015-present, Haltu Oy
 * Released under the MIT license
 * https://github.com/haltu/muuri/blob/master/LICENSE.md
 */

import { EVENT_BEFORE_SEND, EVENT_BEFORE_RECEIVE, EVENT_SEND, EVENT_RECEIVE } from '../constants';

import ItemDrag from './ItemDrag';

import addClass from '../utils/addClass';
import getOffsetDiff from '../utils/getOffsetDiff';
import getTranslate from '../utils/getTranslate';
import arrayInsert from '../utils/arrayInsert';
import normalizeArrayIndex from '../utils/normalizeArrayIndex';
import removeClass from '../utils/removeClass';

/**
 * The migrate process handler constructor.
 *
 * @class
 * @param {Item} item
 */
function ItemMigrate(item) {
  // Private props.
  this._item = item;
  this._isActive = false;
  this._isDestroyed = false;
  this._container = false;
  this._containerDiffX = 0;
  this._containerDiffY = 0;
}

/**
 * Public prototype methods
 * ************************
 */

/**
 * Start the migrate process of an item.
 *
 * @public
 * @param {Grid} targetGrid
 * @param {(HTMLElement|Number|Item)} position
 * @param {HTMLElement} [container]
 */
ItemMigrate.prototype.start = function (targetGrid, position, container) {
  if (this._isDestroyed) return;

  var targetItems = targetGrid._items;
  var targetIndex;

  // Get target index.
  if (typeof position === 'number') {
    targetIndex = normalizeArrayIndex(targetItems, position, 1);
  } else {
    var targetItem = targetGrid.getItem(position);
    if (!targetItem) return;
    targetIndex = targetItems.indexOf(targetItem);
  }

  runMigration(this, targetGrid, targetIndex, container, null);
};

/**
 * Start the migrate process of one item as part of a batch send transaction.
 * Unlike {@link ItemMigrate#start} the target index is resolved by the batch
 * orchestrator (so the whole batch is inserted as one contiguous block) and
 * the send/receive events are not emitted immediately. Instead the event
 * descriptors are pushed to `batch.events` and the batch orchestrator replays
 * them only after every item of the batch has been committed. This guarantees
 * that event listeners never observe a state where only part of the batch has
 * been moved.
 *
 * @public
 * @param {Grid} targetGrid
 * @param {Number} targetIndex
 * @param {HTMLElement} [container]
 * @param {Object} batch
 * @param {Number} batch.fromIndex
 *   - The item's index in the source grid at the moment the batch started.
 * @param {Array} batch.events
 *   - Queue where the emitted event descriptors are pushed.
 */
ItemMigrate.prototype.startBatchItem = function (targetGrid, targetIndex, container, batch) {
  if (this._isDestroyed) return;
  runMigration(this, targetGrid, targetIndex, container, batch);
};

/**
 * End the migrate process of an item. This method can be used to abort an
 * ongoing migrate process (animation) or finish the migrate process.
 *
 * @public
 * @param {Boolean} [abort=false]
 *  - Should the migration be aborted?
 * @param {Number} [left]
 *  - The element's current translateX value (optional).
 * @param {Number} [top]
 *  - The element's current translateY value (optional).
 */
ItemMigrate.prototype.stop = function (abort, left, top) {
  if (this._isDestroyed || !this._isActive) return;

  var item = this._item;
  var element = item._element;
  var grid = item.getGrid();
  var gridElement = grid._element;
  var translate;

  if (this._container !== gridElement) {
    if (left === undefined || top === undefined) {
      if (abort) {
        translate = getTranslate(element);
        left = translate.x - this._containerDiffX;
        top = translate.y - this._containerDiffY;
      } else {
        left = item._left;
        top = item._top;
      }
    }

    gridElement.appendChild(element);
    item._setTranslate(left, top);
  }

  this._isActive = false;
  this._container = null;
  this._containerDiffX = 0;
  this._containerDiffY = 0;
};

/**
 * Destroy instance.
 *
 * @public
 */
ItemMigrate.prototype.destroy = function () {
  if (this._isDestroyed) return;
  this.stop(true);
  this._item = null;
  this._isDestroyed = true;
};

/**
 * Run the actual migration of a single item. This is the shared core used by
 * both the single item `send` flow and the atomic `batchSend` flow.
 *
 * @private
 * @param {ItemMigrate} migrate
 * @param {Grid} targetGrid
 * @param {Number} targetIndex
 * @param {HTMLElement} [container]
 * @param {?Object} batch
 *   - `null` for the regular single-item flow; a batch context object (see
 *     {@link ItemMigrate#startBatchItem}) for batch transfers.
 */
function runMigration(migrate, targetGrid, targetIndex, container, batch) {
  var item = migrate._item;
  var element = item._element;
  var isActive = item.isActive();
  var isVisible = item.isVisible();
  var grid = item.getGrid();
  var settings = grid._settings;
  var targetSettings = targetGrid._settings;
  var targetElement = targetGrid._element;
  var targetItems = targetGrid._items;
  var sourceIndex = grid._items.indexOf(item);
  var eventFromIndex = batch ? batch.fromIndex : sourceIndex;
  var targetContainer = container || document.body;
  var currentContainer;
  var offsetDiff;
  var containerDiff;
  var translate;
  var translateX;
  var translateY;
  var currentVisClass;
  var nextVisClass;

  // Capture the item's current screen position before ending any ongoing
  // displacement (layout animation, migration or drag release). The captured
  // values are used when stopping the old processes so the element continues
  // from its current position instead of flashing back to old coordinates.
  if (item.isPositioning() || migrate._isActive || item.isReleasing()) {
    translate = getTranslate(element);
    translateX = translate.x;
    translateY = translate.y;
  }

  // Abort current positioning.
  if (item.isPositioning()) {
    item._layout.stop(true, translateX, translateY);
  }

  // Abort current migration.
  if (migrate._isActive) {
    translateX -= migrate._containerDiffX;
    translateY -= migrate._containerDiffY;
    migrate.stop(true, translateX, translateY);
  }

  // Abort current release.
  if (item.isReleasing()) {
    translateX -= item._dragRelease._containerDiffX;
    translateY -= item._dragRelease._containerDiffY;
    item._dragRelease.stop(true, translateX, translateY);
  }

  // Stop current visibility animation.
  item._visibility.stop(true);

  // Destroy current drag.
  if (item._drag) item._drag.destroy();

  // Emit the migration events (or queue them for the batch orchestrator). A
  // fresh payload object is created for every event, matching the behavior of
  // the single-item send flow.
  emitMigrationEvent(
    batch,
    grid,
    EVENT_BEFORE_SEND,
    item,
    grid,
    eventFromIndex,
    targetGrid,
    targetIndex
  );
  emitMigrationEvent(
    batch,
    targetGrid,
    EVENT_BEFORE_RECEIVE,
    item,
    grid,
    eventFromIndex,
    targetGrid,
    targetIndex
  );

  // Update item class.
  if (settings.itemClass !== targetSettings.itemClass) {
    removeClass(element, settings.itemClass);
    addClass(element, targetSettings.itemClass);
  }

  // Update visibility class.
  currentVisClass = isVisible ? settings.itemVisibleClass : settings.itemHiddenClass;
  nextVisClass = isVisible ? targetSettings.itemVisibleClass : targetSettings.itemHiddenClass;
  if (currentVisClass !== nextVisClass) {
    removeClass(element, currentVisClass);
    addClass(element, nextVisClass);
  }

  // Move item instance from current grid to target grid. Note that the source
  // index is read live here: in a batch the earlier items may already have
  // been removed from the source array.
  grid._items.splice(sourceIndex, 1);
  arrayInsert(targetItems, item, targetIndex);

  // Update item's grid id reference.
  item._gridId = targetGrid._id;

  // If item is active we need to move the item inside the target container for
  // the duration of the (potential) animation if it's different than the
  // current container.
  if (isActive) {
    currentContainer = element.parentNode;
    if (targetContainer !== currentContainer) {
      targetContainer.appendChild(element);
      offsetDiff = getOffsetDiff(targetContainer, currentContainer, true);
      if (!translate) {
        translate = getTranslate(element);
        translateX = translate.x;
        translateY = translate.y;
      }
      item._setTranslate(translateX + offsetDiff.left, translateY + offsetDiff.top);
    }
  }
  // If item is not active let's just append it to the target grid's element.
  else {
    targetElement.appendChild(element);
  }

  // Update child element's styles to reflect the current visibility state.
  item._visibility.setStyles(
    isVisible ? targetSettings.visibleStyles : targetSettings.hiddenStyles
  );

  // Get offset diff for the migration data, if the item is active.
  if (isActive) {
    containerDiff = getOffsetDiff(targetContainer, targetElement, true);
  }

  // Update item's cached dimensions.
  item._refreshDimensions();

  // Reset item's sort data.
  item._sortData = null;

  // Create new drag handler.
  item._drag = targetSettings.dragEnabled ? new ItemDrag(item) : null;

  // Setup migration data.
  if (isActive) {
    migrate._isActive = true;
    migrate._container = targetContainer;
    migrate._containerDiffX = containerDiff.left;
    migrate._containerDiffY = containerDiff.top;
  } else {
    migrate._isActive = false;
    migrate._container = null;
    migrate._containerDiffX = 0;
    migrate._containerDiffY = 0;
  }

  // Emit send event (or queue it for the batch orchestrator).
  emitMigrationEvent(batch, grid, EVENT_SEND, item, grid, eventFromIndex, targetGrid, targetIndex);

  // Emit receive event (or queue it for the batch orchestrator).
  emitMigrationEvent(
    batch,
    targetGrid,
    EVENT_RECEIVE,
    item,
    grid,
    eventFromIndex,
    targetGrid,
    targetIndex
  );
}

/**
 * Emit a migration event immediately in the single-item flow, or push the
 * event descriptor to the batch queue so the batch orchestrator can replay it
 * after the whole batch has been committed.
 *
 * @private
 * @param {?Object} batch
 * @param {Grid} grid
 * @param {String} event
 * @param {Item} item
 * @param {Grid} fromGrid
 * @param {Number} fromIndex
 * @param {Grid} toGrid
 * @param {Number} toIndex
 */
function emitMigrationEvent(batch, grid, event, item, fromGrid, fromIndex, toGrid, toIndex) {
  var data = {
    item: item,
    fromGrid: fromGrid,
    fromIndex: fromIndex,
    toGrid: toGrid,
    toIndex: toIndex,
  };

  if (batch) {
    batch.events.push({ grid: grid, event: event, data: data });
    return;
  }

  if (grid._hasListeners(event)) {
    grid._emit(event, data);
  }
}

export default ItemMigrate;
