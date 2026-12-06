import {createElement} from 'react';
import {find, fixLayoutData, Filter} from '../../src/Algorithm';
import type {LayoutBase, LayoutData, PanelData, TabData} from '../../src/DockData';
import {captureClosedTab, placeReopenedTab} from '../../src/ReopenClosed';

function tab(id: string, group?: string): TabData {
  return {id, title: `Tab ${id}`, content: createElement('div', null, id), closable: true, group};
}

function build(saved: LayoutBase): LayoutData {
  return fixLayoutData(saved as LayoutData);
}

function close(layout: LayoutData, id: string) {
  const target = find(layout, id, Filter.AnyTab) as TabData;
  const record = captureClosedTab(target);
  expect(record).toBeTruthy();
  const panel = target.parent;
  const idx = panel.tabs.indexOf(target);
  panel.tabs.splice(idx, 1);
  return fixLayoutData(layout);
}

describe('closed-tab placement logic', () => {
  it('captures the panel, tab neighbors and every ancestor adjacency', () => {
    const layout = build({
      dockbox: {mode: 'horizontal', children: [
        {id: 'vbox', mode: 'vertical', children: [
          {id: 'p1', tabs: [tab('a'), tab('b'), tab('c')], activeId: 'b'},
          {id: 'p2', tabs: [tab('d')]},
        ]},
        {id: 'p3', tabs: [tab('e')]},
      ]},
    });
    const b = find(layout, 'b', Filter.AnyTab) as TabData;
    const record = captureClosedTab(b, (t) => ({id: t.id, saved: true}));
    expect(record.tab).toEqual({id: 'b', saved: true});
    expect(record.panelId).toBe('p1');
    expect(record.leftId).toBe('a');
    expect(record.rightId).toBe('c');
    expect(record.levels[0]).toMatchObject({boxId: 'vbox', mode: 'vertical'});
    expect(record.levels[0].left).toBeUndefined();
    expect(record.levels[0].right).toMatchObject({id: 'p2', isBox: false});
    expect(record.levels[1].mode).toBe('horizontal');
    expect(record.levels[1].right).toMatchObject({id: 'p3', isBox: false});
  });

  it('inserts before a surviving right neighbor, otherwise after the left neighbor', () => {
    // right neighbor still present
    let layout = build({dockbox: {mode: 'horizontal', children: [
      {id: 'p1', tabs: [tab('a'), tab('b'), tab('c')], activeId: 'a'},
    ]}});
    const bRecord = captureClosedTab(find(layout, 'b', Filter.AnyTab) as TabData);
    layout = close(layout, 'b');
    const withB = placeReopenedTab(layout, tab('b'), bRecord);
    expect((find(withB, 'p1', Filter.Docked | Filter.Panel) as PanelData).tabs.map((t) => t.id))
      .toEqual(['a', 'b', 'c']);

    // only the left neighbor survives: reopen lands after it (fresh layout and
    // freshly loaded tab, mirroring DockLayout which never reuses TabData)
    layout = build({dockbox: {mode: 'horizontal', children: [
      {id: 'p1', tabs: [tab('a'), tab('c')], activeId: 'a'},
    ]}});
    const cRecord = captureClosedTab(find(layout, 'c', Filter.AnyTab) as TabData);
    layout = close(layout, 'c');
    const withC = placeReopenedTab(layout, tab('c'), cRecord);
    expect((find(withC, 'p1', Filter.Docked | Filter.Panel) as PanelData).tabs.map((t) => t.id))
      .toEqual(['a', 'c']);
    expect((find(withC, 'p1', Filter.Docked | Filter.Panel) as PanelData).activeId).toBe('c');
  });

  it('rebuilds a split beside the nearest surviving adjacent subtree, right before left', () => {
    let layout = build({dockbox: {mode: 'horizontal', children: [
      {id: 'vbox', mode: 'vertical', children: [
        {id: 'p1', tabs: [tab('a')]},
        {id: 'p2', tabs: [tab('b')]},
      ]},
      {id: 'p3', tabs: [tab('c')]},
    ]}});
    const record = captureClosedTab(find(layout, 'b', Filter.AnyTab) as TabData);
    layout = close(layout, 'b');
    // empty p2 removed; the vbox collapses, leaving p1 and p3
    expect(find(layout, 'p2')).toBeUndefined();
    const next = placeReopenedTab(layout, tab('b'), record);
    const restored = find(next, 'b', Filter.AnyTab) as TabData;
    const split = restored.parent.parent;
    expect(split.mode).toBe('vertical');
    const order = split.children.map((child) => (child as PanelData).id);
    // p1 was the left neighbor, so the rebuilt panel is after it
    expect(order).toEqual(['p1', restored.parent.id]);
    expect(split.parent.mode).toBe('horizontal');
    // only the requested tab is restored
    expect(find(next, 'b', Filter.AnyTab)).toBeDefined();
  });

  it('falls back to the first same-group panel, then a new end panel', () => {
    let layout = build({dockbox: {mode: 'horizontal', children: [
      {id: 'p1', tabs: [tab('a')]},
      {id: 'p2', tabs: [tab('b', 'tools')]},
    ]}});
    const record = captureClosedTab(find(layout, 'a', Filter.AnyTab) as TabData);
    layout = close(layout, 'a');
    // every anchor gone: append a new panel at the dockbox end
    let next = placeReopenedTab(layout, tab('a'), record);
    let restored = find(next, 'a', Filter.AnyTab) as TabData;
    expect(restored.parent.parent).toBe(next.dockbox);
    expect(restored.parent.activeId).toBe('a');

    // a same-group panel exists when all structural anchors are stale
    layout = build({dockbox: {mode: 'horizontal', children: [{id: 'g1', tabs: [tab('z')]}]}});
    next = placeReopenedTab(layout, tab('a'), {...record, panelId: 'gone', levels: []});
    restored = find(next, 'a', Filter.AnyTab) as TabData;
    expect(restored.parent.id).toBe('g1');
    expect(restored.parent.activeId).toBe('a');
  });

  it('restores float/maximize closures into the dockbox instead of recreating a layer', () => {
    const layout = build({
      dockbox: {mode: 'horizontal', children: [{id: 'p1', tabs: [tab('a')]}]},
      floatbox: {mode: 'float', children: [
        {id: 'f1', x: 1, y: 1, w: 100, h: 100, tabs: [tab('f')]},
      ]},
    });
    const record = captureClosedTab(find(layout, 'f', Filter.AnyTab) as TabData);
    expect(record.layer).toBe('float');
    const closed = close(layout, 'f');
    const next = placeReopenedTab(closed, tab('f'), record);
    const restored = find(next, 'f', Filter.AnyTab) as TabData;
    expect(restored.parent.parent.mode === 'horizontal' || restored.parent.parent.mode === 'vertical').toBe(true);
    expect(next.floatbox.children).toHaveLength(0);

    // a tab closed from the maximized layer is recorded but reopens in dockbox
    const maximized = build({
      dockbox: {mode: 'horizontal', children: [{id: 'p1', tabs: [tab('a')]}]},
      maxbox: {mode: 'maximize', children: [{id: 'm1', tabs: [tab('m')]}]},
    });
    const maxRecord = captureClosedTab(find(maximized, 'm', Filter.Max | Filter.Tab) as TabData);
    expect(maxRecord.layer).toBe('maximize');
    const reopened = placeReopenedTab(close(maximized, 'm'), tab('m'), maxRecord);
    const m = find(reopened, 'm', Filter.AnyTab) as TabData;
    expect(m.parent.parent.mode === 'horizontal' || m.parent.parent.mode === 'vertical').toBe(true);
    expect(reopened.maxbox.children).toHaveLength(0);
  });
});
