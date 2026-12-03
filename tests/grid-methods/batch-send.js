(function (window) {
  var Muuri = window.Muuri;

  QUnit.module('Grid methods');

  /**
   * Create a manual layout-callback gate. The returned `layout` function can
   * be used as a Grid's `layout` option: every layout calculation is computed
   * synchronously but the result is handed to Muuri only when `flush()` is
   * called. This makes it possible to test the window between starting a
   * layout and receiving its data.
   */
  function createDeferredLayout() {
    var pending = [];

    function deferredLayout(grid, layoutId, items, width, height, callback) {
      var slots = new Array(items.length * 2);
      for (var i = 0; i < items.length; i++) {
        slots[i * 2] = 0;
        slots[i * 2 + 1] = i * 80;
      }

      var layout = {
        id: layoutId,
        items: items,
        slots: slots,
        styles: { height: Math.max(0, items.length * 80) + 'px' },
      };
      var entry = { callback: callback, layout: layout };
      pending.push(entry);

      // The cancel hook removes the still-pending calculation (Muuri calls it
      // when a newer layout supersedes this one or when the grid is destroyed).
      return function cancel() {
        var index = pending.indexOf(entry);
        if (index !== -1) pending.splice(index, 1);
      };
    }

    return {
      layout: deferredLayout,
      pending: pending,
      count: function () {
        return pending.length;
      },
      flush: function () {
        var entries = pending.splice(0, pending.length);
        for (var i = 0; i < entries.length; i++) {
          entries[i].callback(entries[i].layout);
        }
      },
    };
  }

  function createPair(sourceCount, targetCount, sourceOptions, targetOptions) {
    var containerA = utils.createGridElements({ itemCount: sourceCount || 6 });
    var containerB = utils.createGridElements({ itemCount: targetCount || 4 });
    var gridA = new Muuri(containerA, sourceOptions || {});
    var gridB = new Muuri(containerB, targetOptions || {});

    return {
      containerA: containerA,
      containerB: containerB,
      gridA: gridA,
      gridB: gridB,
      teardown: function () {
        gridA.destroy();
        gridB.destroy();
        if (containerA.parentNode) containerA.parentNode.removeChild(containerA);
        if (containerB.parentNode) containerB.parentNode.removeChild(containerB);
      },
    };
  }

  QUnit.test('batchSend: should return the instance and move an ordered block', function (assert) {
    var pair = createPair(6, 4);
    var gridA = pair.gridA;
    var gridB = pair.gridB;

    var sourceBefore = gridA.getItems();
    var targetBefore = gridB.getItems();
    var batch = [sourceBefore[1], sourceBefore[3], sourceBefore[5]];
    var remainingSource = [sourceBefore[0], sourceBefore[2], sourceBefore[4]];
    var expectedTarget = [
      targetBefore[0],
      batch[0],
      batch[1],
      batch[2],
      targetBefore[1],
      targetBefore[2],
      targetBefore[3],
    ];

    assert.strictEqual(
      gridA.batchSend(batch, gridB, 1, { layoutSender: 'instant', layoutReceiver: 'instant' }),
      gridA,
      'batchSend should return the source grid instance'
    );

    assert.deepEqual(
      utils.idList(gridA.getItems()),
      utils.idList(remainingSource),
      'source grid should keep the non-transferred items in their original order'
    );
    assert.deepEqual(
      utils.idList(gridB.getItems()),
      utils.idList(expectedTarget),
      'target grid should contain the batch block at the insertion index in source order'
    );

    for (var i = 0; i < batch.length; i++) {
      assert.strictEqual(
        gridB.getItems()[1 + i],
        batch[i],
        'batch item ' + i + ' should be at target index ' + (1 + i)
      );
      assert.strictEqual(
        batch[i].getGrid(),
        gridB,
        'batch item ' + i + ' ownership should be the target grid'
      );
      assert.strictEqual(
        gridA.getItem(batch[i]),
        null,
        'source grid should no longer resolve batch item ' + i
      );
      assert.strictEqual(
        batch[i].getElement().parentNode,
        pair.containerB,
        'batch item ' + i + ' element should end up inside the target container'
      );
    }

    pair.teardown();
  });

  QUnit.test('batchSend: should support numeric, item and negative positions', function (assert) {
    var pair = createPair(5, 3);
    var gridA = pair.gridA;
    var gridB = pair.gridB;

    // Insert at numeric index 0.
    var batch1 = [gridA.getItems()[0], gridA.getItems()[1]];
    gridA.batchSend(batch1, gridB, 0, {
      appendTo: pair.containerB,
      layoutSender: false,
      layoutReceiver: false,
    });
    assert.deepEqual(
      utils.idList(gridB.getItems().slice(0, 2)),
      utils.idList(batch1),
      'numeric position 0 should insert the block before the first target item'
    );

    // Insert before a specific target item instance.
    var targetItem = gridB.getItems()[2];
    var batch2 = [gridA.getItems()[0]];
    gridA.batchSend(batch2, gridB, targetItem, {
      appendTo: pair.containerB,
      layoutSender: false,
      layoutReceiver: false,
    });
    assert.strictEqual(
      gridB.getItems()[gridB.getItems().indexOf(targetItem) - 1],
      batch2[0],
      'item position should insert the block immediately before the referenced target item'
    );

    // Negative index appends the block at the end.
    var batch3 = [gridA.getItems()[0], gridA.getItems()[1]];
    gridA.batchSend(batch3, gridB, -1, {
      appendTo: pair.containerB,
      layoutSender: false,
      layoutReceiver: false,
    });
    var targetItems = gridB.getItems();
    assert.strictEqual(
      targetItems[targetItems.length - 2],
      batch3[0],
      'negative position should place the first batch item near the end'
    );
    assert.strictEqual(
      targetItems[targetItems.length - 1],
      batch3[1],
      'negative position should place the last batch item at the end'
    );

    pair.teardown();
  });

  QUnit.test('batchSend: should validate items and no-op safely', function (assert) {
    var pair = createPair(4, 3);
    var gridA = pair.gridA;
    var gridB = pair.gridB;

    var validItem = gridA.getItems()[0];
    var duplicate = gridA.getItems()[1];
    var foreignItem = gridB.getItems()[0];

    gridA.batchSend([validItem, validItem, duplicate, foreignItem, null], gridB, 0, {
      appendTo: pair.containerB,
      layoutSender: false,
      layoutReceiver: false,
    });

    assert.strictEqual(
      gridB.getItems().filter(function (item) {
        return item === validItem;
      }).length,
      1,
      'duplicate items should be transferred only once'
    );
    assert.strictEqual(
      gridB.getItems().filter(function (item) {
        return item === duplicate;
      }).length,
      1,
      'valid unique item should be transferred'
    );
    assert.strictEqual(
      gridB.getItems().indexOf(foreignItem) !== -1,
      true,
      'foreign target item should remain untouched'
    );
    assert.strictEqual(gridA.getItems().indexOf(validItem), -1, 'valid item left the source');

    assert.strictEqual(gridA.batchSend([], gridB, 0), gridA, 'empty batch returns the grid');
    assert.strictEqual(gridA.batchSend(null, gridB, 0), gridA, 'non-array batch returns the grid');
    assert.strictEqual(gridA.batchSend(gridA.getItems(), gridA, 0), gridA, 'same grid is a no-op');

    gridB.destroy();
    assert.strictEqual(
      gridA.batchSend(gridA.getItems(), gridB, 0),
      gridA,
      'destroyed target is a no-op'
    );

    gridA.destroy();
    if (pair.containerA.parentNode) pair.containerA.parentNode.removeChild(pair.containerA);
    if (pair.containerB.parentNode) pair.containerB.parentNode.removeChild(pair.containerB);
  });

  QUnit.test(
    'batchSend: should commit the whole batch before events and start one layout per grid',
    function (assert) {
      var pair = createPair(6, 4);
      var gridA = pair.gridA;
      var gridB = pair.gridB;

      var batch = [gridA.getItems()[0], gridA.getItems()[2], gridA.getItems()[4]];
      var sendEventCount = 0;
      var receiveEventCount = 0;
      var batchSendCount = 0;
      var batchReceiveCount = 0;
      var layoutStartA = 0;
      var layoutStartB = 0;
      var layoutEndA = 0;
      var layoutEndB = 0;
      var sawSplitState = false;
      var eventOrder = [];

      function assertFinalStateDuringCallback(label) {
        for (var i = 0; i < batch.length; i++) {
          if (gridA.getItems().indexOf(batch[i]) !== -1) sawSplitState = true;
          if (gridB.getItems().indexOf(batch[i]) === -1) sawSplitState = true;
        }
        assert.deepEqual(
          utils.idList(gridB.getItems()).slice(0, batch.length),
          utils.idList(batch),
          label + ': target order should already be final'
        );
      }

      gridA.on('batchSend', function (data) {
        batchSendCount++;
        eventOrder.push('batchSend');
        assert.strictEqual(data.items.length, 3, 'batchSend payload should contain all items');
        assert.deepEqual(
          data.fromIndices,
          [0, 2, 4],
          'batchSend payload should carry source indices'
        );
        assert.strictEqual(data.toIndex, 0, 'batchSend payload should carry the target index');
        assertFinalStateDuringCallback('batchSend');
      });
      gridB.on('batchReceive', function (data) {
        batchReceiveCount++;
        eventOrder.push('batchReceive');
        assert.strictEqual(data.items.length, 3, 'batchReceive payload should contain all items');
      });

      gridA.on('beforeSend', function () {
        eventOrder.push('beforeSend');
        assertFinalStateDuringCallback('beforeSend');
      });
      gridB.on('beforeReceive', function () {
        eventOrder.push('beforeReceive');
        assertFinalStateDuringCallback('beforeReceive');
      });
      gridA.on('send', function (data) {
        sendEventCount++;
        eventOrder.push('send');
        assertFinalStateDuringCallback('send');
        assert.strictEqual(
          data.item.getElement().parentNode,
          document.body,
          'send callback fires before the receiver layout moves the element out of the appendTo container'
        );
      });
      gridB.on('receive', function () {
        receiveEventCount++;
        eventOrder.push('receive');
        assertFinalStateDuringCallback('receive');
      });

      gridA.on('layoutStart', function () {
        layoutStartA++;
      });
      gridB.on('layoutStart', function () {
        layoutStartB++;
      });
      gridA.on('layoutEnd', function () {
        layoutEndA++;
      });
      gridB.on('layoutEnd', function () {
        layoutEndB++;
      });

      gridA.batchSend(batch, gridB, 0, {
        layoutSender: 'instant',
        layoutReceiver: 'instant',
      });

      assert.strictEqual(
        sawSplitState,
        false,
        'no event listener should observe a half-transferred batch'
      );
      assert.strictEqual(sendEventCount, 3, 'one send event per batch item should be replayed');
      assert.strictEqual(
        receiveEventCount,
        3,
        'one receive event per batch item should be replayed'
      );
      assert.strictEqual(batchSendCount, 1, 'one batchSend event should be emitted');
      assert.strictEqual(batchReceiveCount, 1, 'one batchReceive event should be emitted');
      assert.strictEqual(layoutStartA, 1, 'source should start exactly one layout');
      assert.strictEqual(layoutStartB, 1, 'target should start exactly one layout');
      assert.strictEqual(layoutEndA, 1, 'source should finish exactly one layout');
      assert.strictEqual(layoutEndB, 1, 'target should finish exactly one layout');
      assert.ok(
        eventOrder.indexOf('batchSend') < eventOrder.indexOf('send'),
        'batch notification should be emitted before per-item events'
      );

      pair.teardown();
    }
  );

  QUnit.test('batchSend: appendTo option controls the temporary parent node', function (assert) {
    var pair = createPair(4, 3);
    var gridA = pair.gridA;
    var gridB = pair.gridB;

    var batch = [gridA.getItems()[0], gridA.getItems()[1]];
    gridA.batchSend(batch, gridB, 0, {
      appendTo: pair.containerB,
      layoutSender: false,
      layoutReceiver: false,
    });

    for (var i = 0; i < batch.length; i++) {
      assert.strictEqual(
        batch[i].getElement().parentNode,
        pair.containerB,
        'item element should be parented by the provided appendTo element immediately'
      );
    }
    assert.deepEqual(
      utils.idList(gridB.getItems()).slice(0, 2),
      utils.idList(batch),
      'target order should match the batch order'
    );
    assert.deepEqual(
      utils.idList(gridA.getItems()),
      utils.idList([gridA.getItems()[0], gridA.getItems()[1]]),
      'source order should keep the remaining items'
    );

    pair.teardown();
  });

  QUnit.test(
    'batchSend: works with a manually deferred layout callback and flushes on demand',
    function (assert) {
      var gateA = createDeferredLayout();
      var gateB = createDeferredLayout();
      var containerA = utils.createGridElements({ itemCount: 5 });
      var containerB = utils.createGridElements({ itemCount: 3 });
      var gridA = new Muuri(containerA, {
        layoutOnInit: false,
        layout: gateA.layout,
        layoutDuration: 0,
      });
      var gridB = new Muuri(containerB, {
        layoutOnInit: false,
        layout: gateB.layout,
        layoutDuration: 0,
      });

      // Deliver the initial (deferred) layouts.
      gridA.layout(true);
      gridB.layout(true);
      gateA.flush();
      gateB.flush();

      var sourceItems = gridA.getItems();
      var targetBefore = gridB.getItems();
      var batch = [sourceItems[0], sourceItems[2], sourceItems[4]];
      var remainingSource = [sourceItems[1], sourceItems[3]];
      var expectedTarget = [
        batch[0],
        batch[1],
        batch[2],
        targetBefore[0],
        targetBefore[1],
        targetBefore[2],
      ];

      var layoutStartB = 0;
      var layoutEndB = 0;
      gridB.on('layoutStart', function () {
        layoutStartB++;
      });
      gridB.on('layoutEnd', function () {
        layoutEndB++;
      });

      gridA.batchSend(batch, gridB, 0, { appendTo: containerB });

      // The custom layout callbacks are still waiting to be flushed.
      assert.strictEqual(gateA.count(), 1, 'sender layout calculation should be deferred');
      assert.strictEqual(gateB.count(), 1, 'receiver layout calculation should be deferred');
      assert.strictEqual(
        layoutStartB,
        0,
        'layoutStart should not fire before the callback is flushed'
      );
      assert.strictEqual(layoutEndB, 0, 'layoutEnd should not fire before the callback is flushed');

      // But the item order and DOM parents are already final.
      assert.deepEqual(
        utils.idList(gridA.getItems()),
        utils.idList(remainingSource),
        'source order should be final while layout is deferred'
      );
      assert.deepEqual(
        utils.idList(gridB.getItems()),
        utils.idList(expectedTarget),
        'target order should be final while layout is deferred'
      );
      for (var i = 0; i < batch.length; i++) {
        assert.strictEqual(
          batch[i].getElement().parentNode,
          containerB,
          'batch item should already live in the target container'
        );
      }

      var receiverEntry = gateB.pending[0];

      // Flush the sender layout first, then the receiver layout.
      gateA.flush();
      assert.strictEqual(gateA.count(), 0, 'sender gate should be emptied by flush');
      gateB.flush();

      assert.strictEqual(
        layoutStartB,
        1,
        'receiver should emit exactly one layoutStart after flush'
      );
      assert.strictEqual(layoutEndB, 1, 'receiver should emit exactly one layoutEnd after flush');
      assert.strictEqual(
        gridB._layout.id,
        receiverEntry.layout.id,
        'flushed deferred layout data should be applied'
      );
      assert.strictEqual(
        gridB.getItems()[0],
        batch[0],
        'first batch item should lead the target order'
      );
      assert.strictEqual(batch[0].getPosition().left, 0, 'deferred layout slots should be applied');

      gridA.destroy();
      gridB.destroy();
      containerA.parentNode.removeChild(containerA);
      containerB.parentNode.removeChild(containerB);
    }
  );

  QUnit.test(
    'batchSend: destroying target before a deferred callback flushes cleans items and ignores stale callbacks',
    function (assert) {
      var gateB = createDeferredLayout();
      var containerA = utils.createGridElements({ itemCount: 4 });
      var containerB = utils.createGridElements({ itemCount: 3 });
      var gridA = new Muuri(containerA, { layoutOnInit: false, layoutDuration: 0 });
      var gridB = new Muuri(containerB, {
        layoutOnInit: false,
        layout: gateB.layout,
        layoutDuration: 0,
      });

      gridA.layout(true);
      gridB.layout(true);
      gateB.flush();
      var initialTargetLayoutId = gridB._layout.id;

      var batch = [gridA.getItems()[0], gridA.getItems()[2]];
      var elements = batch.map(function (item) {
        return item.getElement();
      });
      // The batch takes source indices 0 and 2; indices 1 and 3 stay behind.
      var remainingSource = [gridA.getItems()[1], gridA.getItems()[3]];

      gridA.batchSend(batch, gridB, 0, {
        appendTo: containerB,
        layoutSender: 'instant',
        layoutReceiver: true,
      });

      assert.strictEqual(gateB.count(), 1, 'target layout callback should still be pending');
      var pendingEntry = gateB.pending[0];
      assert.deepEqual(
        utils.idList(gridB.getItems()).slice(0, 2),
        utils.idList(batch),
        'transferred items should already belong to the target'
      );

      // Destroy the target grid while its layout calculation has not returned.
      gridB.destroy();
      assert.strictEqual(gridB._isDestroyed, true, 'target grid should be flagged destroyed');

      for (var i = 0; i < batch.length; i++) {
        var item = batch[i];
        var el = elements[i];
        assert.strictEqual(
          item.isDestroyed(),
          true,
          'transferred item should have clear (destroyed) ownership via the target grid'
        );
        assert.ok(
          !el.classList.contains('muuri-item-positioning'),
          'positioning class should be cleaned from transferred item ' + i
        );
        assert.ok(
          !el.classList.contains('muuri-item-releasing'),
          'releasing class should be cleaned from transferred item ' + i
        );
        assert.ok(
          !el.classList.contains('muuri-item-dragging'),
          'dragging class should be cleaned from transferred item ' + i
        );
        assert.strictEqual(
          el.style.transform,
          '',
          'inline transform should be cleaned from transferred item ' + i
        );
      }

      // The late layout callback (and any other stale callback) must be ignored
      // and must not throw.
      pendingEntry.callback(pendingEntry.layout);
      pendingEntry.callback({ id: 999999, items: [], slots: [] });
      assert.strictEqual(
        gridB._layout.id,
        initialTargetLayoutId,
        'stale callbacks must not touch the destroyed grid layout'
      );

      // The source grid remains usable and its remaining items can be cleaned
      // through the public remove API.
      assert.deepEqual(
        utils.idList(gridA.getItems()),
        utils.idList(remainingSource),
        'source items remain intact'
      );
      gridA.remove(remainingSource, { removeElements: true, layout: false });
      assert.strictEqual(
        gridA.getItems().length,
        0,
        'remaining source items can be removed via the public API'
      );

      gridA.destroy();
      containerA.parentNode.removeChild(containerA);
      containerB.parentNode.removeChild(containerB);
    }
  );

  QUnit.test(
    'batchSend: a stale deferred layout callback cannot overwrite a newer batch layout',
    function (assert) {
      var gateB = createDeferredLayout();
      var containerA = utils.createGridElements({ itemCount: 6 });
      var containerB = utils.createGridElements({ itemCount: 2 });
      var gridA = new Muuri(containerA, { layoutOnInit: false, layoutDuration: 0 });
      var gridB = new Muuri(containerB, {
        layoutOnInit: false,
        layout: gateB.layout,
        layoutDuration: 0,
      });

      gridA.layout(true);
      gridB.layout(true);
      gateB.flush();

      // First batch: its target layout stays pending as L1.
      var batch1 = [gridA.getItems()[0], gridA.getItems()[1], gridA.getItems()[2]];
      gridA.batchSend(batch1, gridB, 0, {
        appendTo: containerB,
        layoutSender: 'instant',
        layoutReceiver: true,
      });
      assert.strictEqual(gateB.count(), 1);
      var l1 = gateB.pending[0];

      // Second batch: supersedes L1 and produces L2.
      var batch2 = [gridA.getItems()[0], gridA.getItems()[1]];
      gridA.batchSend(batch2, gridB, 0, {
        appendTo: containerB,
        layoutSender: 'instant',
        layoutReceiver: true,
      });
      assert.strictEqual(gateB.count(), 1, 'only the newest target layout should remain pending');
      var l2 = gateB.pending[0];
      assert.notStrictEqual(l1.layout.id, l2.layout.id, 'batches get distinct layout ids');
      assert.strictEqual(
        gridB._nextLayoutData.id,
        l2.layout.id,
        'newest layout is the active pending data'
      );

      // Deliver the stale L1 callback late: it must be ignored.
      l1.callback(l1.layout);
      assert.strictEqual(
        gridB._nextLayoutData.id,
        l2.layout.id,
        'stale callback must not replace pending layout'
      );
      assert.notStrictEqual(
        gridB._layout.id,
        l1.layout.id,
        'stale callback must not apply its positions'
      );

      // Deliver L2: the newest batch state wins.
      gateB.flush();
      assert.strictEqual(gridB._layout.id, l2.layout.id, 'newest layout is applied after flush');
      assert.strictEqual(gridB.getItems()[0], batch2[0], 'newest batch leads the target order');
      assert.strictEqual(batch2[0].getPosition().left, 0, 'newest layout positions are applied');

      gridA.destroy();
      gridB.destroy();
      containerA.parentNode.removeChild(containerA);
      containerB.parentNode.removeChild(containerB);
    }
  );

  QUnit.test(
    'batchSend: ends an ongoing drag-release displacement and cleans release styles',
    function (assert) {
      var pair = createPair(6, 3);
      var gridA = pair.gridA;
      var gridB = pair.gridB;

      var releaseItem = gridA.getItems()[0];

      // Simulate an item that has just been released and is animating home.
      releaseItem._dragRelease.start();
      assert.strictEqual(releaseItem.isReleasing(), true, 'release process is active');
      assert.ok(
        releaseItem.getElement().classList.contains('muuri-item-releasing'),
        'releasing class is applied before batch'
      );

      var batch = [releaseItem, gridA.getItems()[1]];
      gridA.batchSend(batch, gridB, 0, {
        appendTo: pair.containerB,
        layoutSender: 'instant',
        layoutReceiver: 'instant',
      });

      assert.strictEqual(releaseItem.isReleasing(), false, 'batch should end the ongoing release');
      assert.ok(
        !releaseItem.getElement().classList.contains('muuri-item-releasing'),
        'releasing class should be removed after batch'
      );
      assert.ok(
        !releaseItem.getElement().classList.contains('muuri-item-positioning'),
        'positioning class should be removed after batch'
      );
      assert.strictEqual(
        releaseItem.getElement().parentNode,
        pair.containerB,
        'released item should end in the target container'
      );
      assert.deepEqual(utils.idList(gridB.getItems()).slice(0, 2), utils.idList(batch));
      assert.strictEqual(
        releaseItem.getGrid(),
        gridB,
        'released item ownership is the target grid'
      );

      pair.teardown();
    }
  );

  QUnit.test(
    'batchSend: interrupts ongoing layout animations, keeps the current screen position and cleans styles',
    function (assert) {
      var done = assert.async();
      var pair = createPair(
        10,
        4,
        { layoutDuration: 400, layoutEasing: 'linear' },
        { layoutDuration: 400, layoutEasing: 'linear' }
      );
      var gridA = pair.gridA;
      var gridB = pair.gridB;
      var containerB = pair.containerB;

      var finished = false;
      function teardown() {
        if (finished) return;
        finished = true;
        pair.teardown();
        done();
      }

      // Start an animated reorder in the source grid so several items are
      // mid-layout-animation when the batch starts.
      gridA.move(0, 8);

      window.setTimeout(function () {
        var positioning = gridA.getItems().filter(function (item) {
          return item.isPositioning();
        });
        assert.ok(positioning.length >= 2, 'at least two source items should be positioning');

        var batch = positioning.slice(0, 2);
        var beforeRects = batch.map(function (item) {
          return item.getElement().getBoundingClientRect();
        });

        gridA.batchSend(batch, gridB, 0, { appendTo: containerB });

        for (var i = 0; i < batch.length; i++) {
          var item = batch[i];
          var el = item.getElement();
          assert.ok(
            !el.classList.contains('muuri-item-positioning'),
            'batch item ' + i + ' positioning class removed immediately'
          );
          assert.ok(
            !el.classList.contains('muuri-item-releasing'),
            'batch item ' + i + ' releasing class removed immediately'
          );
          assert.ok(
            !el.classList.contains('muuri-item-dragging'),
            'batch item ' + i + ' dragging class removed immediately'
          );

          // The transfer must continue from the current screen position rather
          // than flashing back to the old layout coordinates. A real flash
          // would move the item by hundreds of pixels between slots/grids, so
          // a generous tolerance absorbs sub-pixel rounding and reparent math
          // while still catching the regression.
          var afterRect = el.getBoundingClientRect();
          assert.ok(
            Math.abs(afterRect.left - beforeRects[i].left) <= 15,
            'batch item ' + i + ' x position is preserved when the batch starts'
          );
          assert.ok(
            Math.abs(afterRect.top - beforeRects[i].top) <= 15,
            'batch item ' + i + ' y position is preserved when the batch starts'
          );
        }

        assert.deepEqual(
          utils.idList(gridB.getItems()).slice(0, batch.length),
          utils.idList(batch),
          'target order contains the interrupted batch'
        );

        // Let the receiver layout animation settle and verify final cleanup.
        window.setTimeout(function () {
          for (var j = 0; j < batch.length; j++) {
            var settledItem = batch[j];
            var settledEl = settledItem.getElement();
            assert.strictEqual(
              settledItem.isPositioning(),
              false,
              'batch item finished positioning'
            );
            assert.ok(
              !settledEl.classList.contains('muuri-item-positioning'),
              'no positioning class remains after layout end'
            );
            assert.ok(
              !settledEl.classList.contains('muuri-item-releasing'),
              'no releasing class remains after layout end'
            );
            assert.strictEqual(
              settledEl.parentNode,
              containerB,
              'batch item settled inside the target container'
            );
          }
          teardown();
        }, 800);
      }, 150);
    }
  );
})(this);
