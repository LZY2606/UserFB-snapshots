import * as React from 'react';
import {act} from 'react';
import {DockLayout} from '../../src/DockLayout';
import type {LayoutBase, PanelData, TabBase, TabData} from '../../src/DockData';
import {render, mouse} from './render';

const style: React.CSSProperties = {position: 'absolute', inset: 0};

function tab(id: string, group?: string): TabData {
  return {id, title: `Tab ${id}`, content: <div id={id}>Content {id}</div>, closable: true, group};
}

function registryLoader(ids: string[], group?: string) {
  const available = new Set(ids);
  return (saved: TabBase): TabData | null => (available.has(saved.id) ? tab(saved.id, group) : null);
}

function nestedLayout(): LayoutBase {
  return {
    dockbox: {
      mode: 'horizontal',
      children: [
        {
          id: 'vbox', mode: 'vertical', children: [
            {id: 'p1', tabs: [tab('a'), tab('b')], activeId: 'a'},
            {id: 'p2', tabs: [tab('c')]},
          ],
        },
        {id: 'p3', tabs: [tab('d')]},
      ],
    },
  };
}

async function clickClose(container: HTMLElement, id: string) {
  const button = container.querySelector(`.dock-tab[data-node-key="${id}"] .dock-tab-close-btn`) as HTMLElement;
  await act(async () => button.dispatchEvent(new MouseEvent('click', {bubbles: true, cancelable: true})));
}

describe('reopenClosedTab', () => {
  it('rebuilds beside a surviving ancestor subtree after the empty panel is cleaned away', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(r) => { dock = r; }} defaultLayout={nestedLayout()}
                  loadTab={registryLoader(['a', 'b', 'c', 'd'])} style={style}/>
    );
    // close the only tab of p2 through its real close button; the upstream
    // cleanup must remove the now-empty panel and the collapsed vbox
    await clickClose(container, 'c');
    expect(dock.find('c')).toBeUndefined();
    expect(dock.find('p2')).toBeUndefined();
    expect(dock._closedTabs).toHaveLength(1);

    // keep working while the history entry exists: move a surviving tab
    await act(async () => dock.dockMove(dock.find('a') as TabData, 'p3', 'middle'));
    // and adjust a divider size, which must not be overwritten by the reopen
    const divider = container.querySelector('.dock-hbox > .dock-divider') as HTMLElement;
    const rect = divider.getBoundingClientRect();
    await mouse(divider, 'mousedown', rect.left + 2, rect.top + 10);
    await mouse(document, 'mousemove', rect.left + 10, rect.top + 10);
    await mouse(document, 'mousemove', rect.left + 30, rect.top + 10);
    await mouse(document, 'mouseup', rect.left + 30, rect.top + 10);
    const p1SizeBefore = (dock.find('p1') as PanelData).size;
    const p3SizeBefore = (dock.find('p3') as PanelData).size;

    const result = await act(async () => dock.reopenClosedTab());
    expect(result).toBe('restored');
    const restored = dock.find('c') as TabData;
    expect(restored).toBeDefined();
    // freshly loaded content, not the unmounted editor component
    expect(container.querySelector('#c')?.textContent).toBe('Content c');
    const panel = restored.parent;
    expect(panel.activeId).toBe('c');
    // nearest surviving anchor is p1 (the old left neighbor): rebuild after it
    // in a vertical split nested under the horizontal root, without copying p1
    const splitBox = panel.parent;
    expect(splitBox.mode).toBe('vertical');
    const order = splitBox.children.map((child) => (child as PanelData).id);
    expect(order.indexOf(panel.id)).toBeGreaterThan(order.indexOf('p1'));
    expect(splitBox.parent.mode).toBe('horizontal');
    expect(splitBox.parent.children.some((child) => (child as {id: string}).id === 'p3')).toBe(true);
    // the user's later size adjustments survive the reopen
    expect((dock.find('p1') as PanelData).size).toBe(p1SizeBefore);
    expect((dock.find('p3') as PanelData).size).toBe(p3SizeBefore);
    expect(dock._closedTabs).toHaveLength(0);
  });

  it('keeps the original tab order when only one same-panel neighbor survives', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(r) => { dock = r; }}
                  defaultLayout={{dockbox: {mode: 'horizontal', children: [
                    {id: 'p1', tabs: [tab('a'), tab('b')], activeId: 'a'},
                    {id: 'p2', tabs: [tab('c')]},
                  ]}}}
                  loadTab={registryLoader(['a', 'b', 'c'])} style={style}/>
    );
    await clickClose(container, 'b');
    // move c next to a: b's right neighbor is gone, only the left neighbor remains
    await act(async () => dock.dockMove(dock.find('c') as TabData, 'p1', 'middle'));
    expect(await act(async () => dock.reopenClosedTab())).toBe('restored');
    const p1 = dock.find('p1') as PanelData;
    expect(p1.tabs.map((item) => item.id)).toEqual(['a', 'b', 'c']);
    expect(p1.activeId).toBe('b');
    expect(container.querySelector('#b')).toBeDefined();
  });

  it('appends a new dockbox panel when every anchor disappeared', async () => {
    let dock: DockLayout;
    await render(
      <DockLayout ref={(r) => { dock = r; }}
                  defaultLayout={{dockbox: {mode: 'horizontal', children: [
                    {id: 'p1', tabs: [tab('a')]},
                    {id: 'p2', tabs: [tab('b')]},
                  ]}}}
                  loadTab={registryLoader(['a', 'b'])} style={style}/>
    );
    await act(async () => dock.dockMove(dock.find('b') as TabData, null, 'remove'));
    await act(async () => dock.dockMove(dock.find('a') as TabData, null, 'remove'));
    expect(dock._closedTabs.map((record) => record.tab.id)).toEqual(['a', 'b']);
    expect(await act(async () => dock.reopenClosedTab())).toBe('restored');
    const restored = dock.find('a') as TabData;
    expect(restored.parent.parent).toBe(dock.getLayout().dockbox);
    expect(restored.parent.activeId).toBe('a');
    // only the LIFO record was consumed
    expect(dock._closedTabs.map((record) => record.tab.id)).toEqual(['b']);
  });

  it('accepts newer closes while a load is pending and only consumes the in-flight record', async () => {
    let dock: DockLayout;
    let resolveLoad: (loaded: TabData | null) => void;
    const loads: string[] = [];
    const loadClosedTab = vi.fn((saved: TabBase) => {
      loads.push(saved.id);
      return new Promise<TabData | null>((resolve) => {
        resolveLoad = resolve;
      });
    });
    const container = await render(
      <DockLayout ref={(r) => { dock = r; }}
                  defaultLayout={{dockbox: {mode: 'horizontal', children: [
                    {id: 'p1', tabs: [tab('a'), tab('b')], activeId: 'a'},
                    {id: 'p2', tabs: [tab('c')]},
                  ]}}}
                  loadTab={registryLoader(['a', 'b', 'c'])}
                  loadClosedTab={loadClosedTab} style={style}/>
    );
    await act(async () => dock.dockMove(dock.find('b') as TabData, null, 'remove'));
    const first = dock.reopenClosedTab();
    // repeated clicks reuse the same request and a single load
    expect(dock.reopenClosedTab()).toBe(first);
    expect(loads).toEqual(['b']);
    // closing another tab while loading stays on top of the history
    await clickClose(container, 'c');
    expect(dock._closedTabs[0].tab.id).toBe('c');
    await act(async () => resolveLoad(tab('b')));
    expect(await first).toBe('restored');
    expect(loads).toEqual(['b']);
    expect(dock.find('b')).toBeDefined();
    expect(dock._closedTabs.map((record) => record.tab.id)).toEqual(['c']);
  });

  it('keeps the record retryable after a failed load, then restores on retry', async () => {
    let dock: DockLayout;
    let shouldFail = true;
    const container = await render(
      <DockLayout ref={(r) => { dock = r; }}
                  defaultLayout={{dockbox: {mode: 'horizontal', children: [
                    {id: 'p1', tabs: [tab('a')]},
                  ]}}}
                  loadClosedTab={() => {
                    if (shouldFail) {
                      throw new Error('load failed');
                    }
                    return tab('a');
                  }} style={style}/>
    );
    await clickClose(container, 'a');
    expect(await act(async () => dock.reopenClosedTab())).toBe('unavailable');
    expect(dock.find('a')).toBeUndefined();
    expect(dock._closedTabs).toHaveLength(1);
    // the failed reopen added nothing: no docked panel carries the tab
    const dockedPanels = dock.getLayout().dockbox.children.flatMap(function collect(node): PanelData[] {
      return 'tabs' in node ? [node] : node.children.flatMap(collect) as PanelData[];
    });
    expect(dockedPanels.every((panel) => !panel.tabs.some((item) => item.id === 'a'))).toBe(true);
    expect(container.querySelector('#a')).toBeNull();

    shouldFail = false;
    expect(await act(async () => dock.reopenClosedTab())).toBe('restored');
    expect(dock.find('a')).toBeDefined();
    expect(dock._closedTabs).toHaveLength(0);
  });

  it('returns stale without selecting when the same id is reopened manually while loading', async () => {
    let dock: DockLayout;
    let resolveLoad: (loaded: TabData | null) => void;
    const container = await render(
      <DockLayout ref={(r) => { dock = r; }}
                  defaultLayout={{dockbox: {mode: 'horizontal', children: [
                    {id: 'p1', tabs: [tab('a')]},
                    {id: 'p2', tabs: [tab('z')]},
                  ]}}}
                  loadTab={registryLoader(['a', 'z'])}
                  loadClosedTab={() => new Promise<TabData | null>((resolve) => {
                    resolveLoad = resolve;
                  })}
                  style={style}/>
    );
    await clickClose(container, 'a');
    const pending = dock.reopenClosedTab();
    // application re-adds the same tab through the normal docking API
    await act(async () => dock.dockMove({id: 'a'}, 'p2', 'middle'));
    expect(dock.find('a')).toBeDefined();
    const activeAfterManual = (dock.find('p2') as PanelData).activeId;
    await act(async () => resolveLoad(tab('a')));
    expect(await pending).toBe('stale');
    // the late load did not select, replace or move the existing tab
    expect((dock.find('p2') as PanelData).activeId).toBe(activeAfterManual);
    expect(dock._closedTabs).toHaveLength(0);
  });

  it.each([false, true])('controlled owner accepts or rejects close and reopen (accept=%s)', async (accept) => {
    let dock: DockLayout;
    let allowRemove = accept;
    let allowReopen = accept;
    function Owner() {
      const [data, setData] = React.useState<LayoutBase>(() => ({
        dockbox: {mode: 'horizontal', children: [
          {id: 'p1', tabs: [tab('a'), tab('b')], activeId: 'a'},
          {id: 'p2', tabs: [tab('c')]},
        ]},
      }));
      return (
        <DockLayout ref={(r) => { dock = r; }} layout={data}
                    loadTab={registryLoader(['a', 'b', 'c'])}
                    onLayoutChange={(next, _id, direction) => {
                      if (direction === 'remove' && !allowRemove) {
                        return;
                      }
                      if (direction === 'reopen' && !allowReopen) {
                        return;
                      }
                      setData(next);
                    }} style={style}/>
      );
    }
    await render(<Owner/>);
    await act(async () => dock.dockMove(dock.find('a') as TabData, null, 'remove'));
    if (accept) {
      expect(dock.find('a')).toBeUndefined();
      expect(dock._closedTabs).toHaveLength(1);
      expect(await act(async () => dock.reopenClosedTab())).toBe('restored');
      expect(dock.find('a')).toBeDefined();
      expect(dock._closedTabs).toHaveLength(0);
    } else {
      expect(dock.find('a')).toBeDefined();
      expect(dock._closedTabs).toHaveLength(0);
      // once the parent accepts removal, rejection of reopen still leaves a retry
      allowRemove = true;
      await act(async () => dock.dockMove(dock.find('a') as TabData, null, 'remove'));
      expect(dock._closedTabs).toHaveLength(1);
      expect(await act(async () => dock.reopenClosedTab())).toBe('unavailable');
      expect(dock.find('a')).toBeUndefined();
      expect(dock._closedTabs).toHaveLength(1);
      allowReopen = true;
      expect(await act(async () => dock.reopenClosedTab())).toBe('restored');
      expect(dock.find('a')).toBeDefined();
    }
  });

  it('marks a late load stale after loadLayout replaces the layout and clears the history', async () => {
    let dock: DockLayout;
    let resolveLoad: (loaded: TabData | null) => void;
    const replacement: LayoutBase = {
      dockbox: {mode: 'horizontal', children: [{id: 'q1', tabs: [tab('q')]}]},
    };
    await render(
      <DockLayout ref={(r) => { dock = r; }}
                  defaultLayout={{dockbox: {mode: 'horizontal', children: [
                    {id: 'p1', tabs: [tab('a')]},
                  ]}}}
                  loadTab={registryLoader(['a', 'q'])}
                  loadClosedTab={() => new Promise<TabData | null>((resolve) => {
                    resolveLoad = resolve;
                  })}
                  style={style}/>
    );
    await act(async () => dock.dockMove(dock.find('a') as TabData, null, 'remove'));
    const pending = dock.reopenClosedTab();
    await act(async () => dock.loadLayout(replacement));
    expect(dock._closedTabs).toHaveLength(0);
    await act(async () => resolveLoad(tab('a')));
    expect(await pending).toBe('stale');
    expect(dock.find('a')).toBeUndefined();
    expect(dock.find('q')).toBeDefined();
  });

  it('records float closures, restores into the dockbox, and ignores drags and panel removals', async () => {
    let dock: DockLayout;
    const initial: LayoutBase = {
      dockbox: {mode: 'horizontal', children: [{id: 'p1', tabs: [tab('a')]}]},
      floatbox: {
        mode: 'float',
        children: [{id: 'f1', x: 20, y: 20, w: 240, h: 180, tabs: [tab('f')]}],
      },
    };
    await render(
      <DockLayout ref={(r) => { dock = r; }} defaultLayout={initial}
                  loadTab={registryLoader(['a', 'f'])} style={style}/>
    );
    // drags never enter the history
    await act(async () => dock.dockMove(dock.find('a') as TabData, 'p1', 'middle'));
    expect(dock._closedTabs).toHaveLength(0);
    await act(async () => dock.dockMove(dock.find('f') as TabData, null, 'remove'));
    expect(dock._closedTabs[0].layer).toBe('float');
    expect(await act(async () => dock.reopenClosedTab())).toBe('restored');
    const restored = dock.find('f') as TabData;
    expect(['horizontal', 'vertical']).toContain(restored.parent.parent.mode);
    expect(dock.getLayout().floatbox.children).toHaveLength(0);

    // whole-panel removal is not recorded
    const lonePanel = dock.find('p1') as PanelData;
    await act(async () => dock.dockMove(lonePanel, null, 'remove'));
    expect(dock._closedTabs).toHaveLength(0);
  });

  it('caps the LIFO history at 20 entries', async () => {
    let dock: DockLayout;
    const many = Array.from({length: 22}, (_item, index) => tab(`t${index}`));
    await render(
      <DockLayout ref={(r) => { dock = r; }}
                  defaultLayout={{dockbox: {mode: 'horizontal', children: [
                    {id: 'p1', tabs: many},
                    {id: 'p2', tabs: [tab('keep')]},
                  ]}}}
                  loadTab={registryLoader([...many.map((item) => item.id), 'keep'])}
                  style={style}/>
    );
    for (const item of many) {
      await act(async () => dock.dockMove(dock.find(item.id) as TabData, null, 'remove'));
    }
    expect(dock._closedTabs).toHaveLength(20);
    expect(dock._closedTabs[0].tab.id).toBe('t21');
    expect(dock._closedTabs[19].tab.id).toBe('t2');
    expect(await act(async () => dock.reopenClosedTab())).toBe('restored');
    expect(dock.find('t21')).toBeDefined();
    expect(dock._closedTabs).toHaveLength(19);
  });

  it('keeps history through accepted controlled drags but clears it on an external layout replacement', async () => {
    let dock: DockLayout;
    let replaceExternally: (next: LayoutBase) => void;
    function Owner() {
      const [data, setData] = React.useState<LayoutBase>(() => ({
        dockbox: {mode: 'horizontal', children: [
          {id: 'p1', tabs: [tab('a'), tab('b')], activeId: 'a'},
          {id: 'p2', tabs: [tab('c')]},
        ]},
      }));
      replaceExternally = setData;
      return (
        <DockLayout ref={(r) => { dock = r; }} layout={data}
                    loadTab={registryLoader(['a', 'b', 'c', 'q'])}
                    onLayoutChange={(next) => setData(next)} style={style}/>
      );
    }
    await render(<Owner/>);
    await act(async () => dock.dockMove(dock.find('b') as TabData, null, 'remove'));
    expect(dock._closedTabs).toHaveLength(1);
    // an accepted drag proposal must not wipe the history
    await act(async () => dock.dockMove(dock.find('a') as TabData, 'p2', 'middle'));
    expect(dock._closedTabs).toHaveLength(1);
    // an externally supplied layout object is a real replacement
    await act(async () => replaceExternally({
      dockbox: {mode: 'horizontal', children: [{id: 'q1', tabs: [tab('q')]}]},
    }));
    expect(dock._closedTabs).toHaveLength(0);
    expect(await act(async () => dock.reopenClosedTab())).toBe('empty');
  });

  it('stales an in-flight request when the controlled layout is replaced externally', async () => {
    let dock: DockLayout;
    let resolveLoad: (loaded: TabData | null) => void;
    let replaceExternally: (next: LayoutBase) => void;
    function Owner() {
      const [data, setData] = React.useState<LayoutBase>(() => ({
        dockbox: {mode: 'horizontal', children: [{id: 'p1', tabs: [tab('a')]}]},
      }));
      replaceExternally = setData;
      return (
        <DockLayout ref={(r) => { dock = r; }} layout={data}
                    loadTab={registryLoader(['a', 'q'])}
                    loadClosedTab={() => new Promise<TabData | null>((resolve) => {
                      resolveLoad = resolve;
                    })}
                    onLayoutChange={(next) => setData(next)} style={style}/>
      );
    }
    await render(<Owner/>);
    await act(async () => dock.dockMove(dock.find('a') as TabData, null, 'remove'));
    const pending = dock.reopenClosedTab();
    await act(async () => replaceExternally({
      dockbox: {mode: 'horizontal', children: [{id: 'q1', tabs: [tab('q')]}]},
    }));
    expect(dock._closedTabs).toHaveLength(0);
    await act(async () => resolveLoad(tab('a')));
    expect(await pending).toBe('stale');
    expect(dock.find('a')).toBeUndefined();
  });

  it('keeps histories and pending requests independent across two DockLayout instances', async () => {
    let first: DockLayout;
    let second: DockLayout;
    await render(
      <>
        <DockLayout ref={(r) => { first = r; }}
                    defaultLayout={{dockbox: {mode: 'horizontal', children: [{id: 'p1', tabs: [tab('a')]}]}}}
                    loadTab={registryLoader(['a'])} style={style}/>
        <DockLayout ref={(r) => { second = r; }}
                    defaultLayout={{dockbox: {mode: 'horizontal', children: [{id: 'p2', tabs: [tab('b')]}]}}}
                    loadTab={registryLoader(['b'])} style={style}/>
      </>
    );
    await act(async () => first.dockMove(first.find('a') as TabData, null, 'remove'));
    expect(first._closedTabs).toHaveLength(1);
    expect(second._closedTabs).toHaveLength(0);
    expect(await act(async () => second.reopenClosedTab())).toBe('empty');
    expect(await act(async () => first.reopenClosedTab())).toBe('restored');
    expect(first.find('a')).toBeDefined();
    expect(second.find('a')).toBeUndefined();
  });
});
