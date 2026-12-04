import * as React from 'react';
import {act} from 'react';
import {page} from 'vitest/browser';
import {DockLayout, type LayoutProps, type ReopenResult} from '../../src/DockLayout';
import type {LayoutBase, PanelData, TabBase, TabData} from '../../src/DockData';
import {render} from './render';

const style: React.CSSProperties = {position: 'absolute', inset: 0};

type Loader = (savedTab: TabBase) => TabData | null | Promise<TabData | null>;

/** The currently installed closed-tab loader for a given render. */
let currentLoader: Loader = () => null;

const loadClosedTab: Loader = (savedTab) => currentLoader(savedTab);

function defs(ids: string[], extra: Partial<TabData> = {}): {[id: string]: TabData} {
  const result: {[id: string]: TabData} = {};
  for (const id of ids) {
    result[id] = {
      title: `Tab ${id}`,
      content: <div data-tab-content={id}>Content {id}</div>,
      closable: true,
      ...extra,
    };
  }
  return result;
}

async function clickClose(container: HTMLElement, id: string) {
  const button = container.querySelector(`.dock-tab[data-node-key="${id}"] .dock-tab-close-btn`);
  if (!button) {
    throw new Error(`close button for ${id} not found`);
  }
  await act(async () => page.elementLocator(button).click());
}

async function reopen(dock: DockLayout): Promise<ReopenResult> {
  let promise: Promise<ReopenResult>;
  await act(async () => {
    promise = dock.reopenClosedTab();
    // Let a synchronous (uncontrolled) restore settle, and let any controlled
    // owner re-render so its acceptance or rejection is observed.
  });
  let result: ReopenResult;
  await act(async () => {
    result = await promise;
  });
  return result;
}

/** Promise + resolvers used to hold a load open. */
function deferred<T>() {
  let resolve: (value: T) => void;
  let reject: (error: unknown) => void;
  const promise = new Promise<T>((res, rej) => {
    resolve = res;
    reject = rej;
  });
  return {promise, resolve, reject};
}

describe('reopen closed tab', () => {
  beforeEach(() => {
    currentLoader = () => null;
  });

  it('reopens before the surviving right neighbor in the original panel', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}, {id: 'c'}]},
        ]},
      }} tabs={defs(['a', 'b', 'c'])} style={style} />
    );
    await clickClose(container, 'b');
    expect(dock.find('b')).toBeUndefined();
    // Content was unloaded immediately.
    expect(container.querySelector('[data-tab-content="b"]')).toBeNull();
    expect(await reopen(dock)).toBe('restored');
    const panel = dock.find('panel') as PanelData;
    expect(panel.tabs.map(({id}) => id)).toEqual(['a', 'b', 'c']);
    expect(panel.activeId).toBe('b');
    expect(container.querySelector('[data-tab-content="b"]')).not.toBeNull();
  });

  it('falls back to the left neighbor when only the left one remains', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}, {id: 'c'}]},
          {id: 'other', tabs: [{id: 'd'}]},
        ]},
      }} tabs={defs(['a', 'b', 'c', 'd'])} style={style} />
    );
    await clickClose(container, 'b');
    // The right neighbor moves to another panel, leaving only the left one.
    await act(async () => dock.dockMove(dock.find('c') as TabData, dock.find('other') as PanelData, 'middle'));
    expect(await reopen(dock)).toBe('restored');
    const panel = dock.find('panel') as PanelData;
    expect(panel.tabs.map(({id}) => id)).toEqual(['a', 'b']);
    expect(panel.activeId).toBe('b');
  });

  it('falls back to the right neighbor when only the right one remains', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}, {id: 'c'}]},
          {id: 'other', tabs: [{id: 'd'}]},
        ]},
      }} tabs={defs(['a', 'b', 'c', 'd'])} style={style} />
    );
    await clickClose(container, 'b');
    await act(async () => dock.dockMove(dock.find('a') as TabData, dock.find('other') as PanelData, 'middle'));
    expect(await reopen(dock)).toBe('restored');
    const panel = dock.find('panel') as PanelData;
    expect(panel.tabs.map(({id}) => id)).toEqual(['b', 'c']);
    expect(panel.activeId).toBe('b');
  });

  it('rebuilds the removed panel using a deeper anchor and recreates the split direction', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'col', mode: 'vertical', size: 200, children: [
            {id: 'top', tabs: [{id: 'a'}]},
            {id: 'bottom', tabs: [{id: 'b'}]},
          ]},
          {id: 'side', size: 300, tabs: [{id: 'c'}]},
        ]},
      }} tabs={defs(['a', 'b', 'c'])} style={style} />
    );
    // Closing the last tab removes the panel and its now-empty vertical box.
    await clickClose(container, 'b');
    expect(dock.find('bottom')).toBeUndefined();
    expect(dock.find('col')).toBeUndefined();
    const top = dock.find('top') as PanelData;
    expect(top.parent).toBe(dock.getLayout().dockbox);

    // Move the surviving tab into the anchor and resize it; no snapshot replay.
    await act(async () => dock.dockMove(dock.find('c') as TabData, dock.find('top') as PanelData, 'middle'));
    expect(dock.find('side')).toBeUndefined();
    (dock.find('top') as PanelData).size = 360;
    await act(async () => dock.onSilentChange(null, 'move'));
    expect((dock.find('top') as PanelData).size).toBe(360);
    expect(dock.getLayout().dockbox.children.length).toBe(1);

    expect(await reopen(dock)).toBe('restored');
    const restored = (dock.find('b') as TabData).parent;
    expect(restored).not.toBe(top);
    expect((dock.find('top') as PanelData).size).toBe(360);
    expect((dock.find('top') as PanelData).tabs.map(({id}) => id)).toEqual(['a', 'c']);
    // The original vertical orientation is recreated for the split.
    expect(dock.getLayout().dockbox.mode).toBe('vertical');
    expect(restored.parent).toBe(dock.getLayout().dockbox);
    expect(restored.activeId).toBe('b');
  });

  it('appends a new panel at the dockbox end when every anchor is gone', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'px', tabs: [{id: 'x'}]},
          {id: 'py', tabs: [{id: 'y'}]},
          {id: 'pz', tabs: [{id: 'z'}]},
        ]},
      }} tabs={defs(['x', 'y', 'z'])} style={style} />
    );
    await clickClose(container, 'y');
    // Whole-panel removals do not create records of their own.
    await act(async () => dock.dockMove(dock.find('px') as PanelData, null, 'remove'));
    await act(async () => dock.dockMove(dock.find('pz') as PanelData, null, 'remove'));
    expect(dock.find('x')).toBeUndefined();
    expect(dock.find('z')).toBeUndefined();

    expect(await reopen(dock)).toBe('restored');
    const y = dock.find('y') as TabData;
    const dockbox = dock.getLayout().dockbox;
    const lastChild = dockbox.children[dockbox.children.length - 1] as PanelData;
    expect(y.parent).toBe(lastChild);
    expect(lastChild.tabs.map(({id}) => id)).toEqual(['y']);
    expect(lastChild.activeId).toBe('y');
  });

  it('appends to the first panel of the same group when no anchor survives', async () => {
    let dock: DockLayout;
    const allTabs = defs(['x', 'y', 'g']);
    allTabs.y = {...allTabs.y, group: 'g'};
    allTabs.g = {...allTabs.g, group: 'g'};
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'px', tabs: [{id: 'x'}]},
          {id: 'py', tabs: [{id: 'y'}], group: 'g'},
        ]},
        floatbox: {mode: 'float', children: [
          {id: 'float-g', tabs: [{id: 'g'}], group: 'g', x: 100, y: 100, w: 200, h: 150},
        ]},
      }} tabs={allTabs} style={style} />
    );
    await clickClose(container, 'y');
    await act(async () => dock.dockMove(dock.find('px') as PanelData, null, 'remove'));
    // Move the same-group floating panel into the dock layout.
    await act(async () => dock.dockMove(dock.find('g') as TabData, dock.getLayout().dockbox, 'left'));
    const gPanel = (dock.find('g') as TabData).parent;
    expect(gPanel.group).toBe('g');

    expect(await reopen(dock)).toBe('restored');
    const target = (dock.find('y') as TabData).parent;
    expect(target.id).toBe(gPanel.id);
    expect(target.activeId).toBe('y');
    expect(target.tabs.map(({id}) => id)).toEqual(['g', 'y']);
  });

  it('returns a floating-panel tab to the main layout instead of re-floating it', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'main', tabs: [{id: 'a'}]},
        ]},
        floatbox: {mode: 'float', children: [
          {id: 'float', tabs: [{id: 'f'}], x: 100, y: 100, w: 200, h: 150},
        ]},
      }} tabs={defs(['a', 'f'])} style={style} />
    );
    await clickClose(container, 'f');
    expect(dock.getLayout().floatbox.children.length).toBe(0);
    expect(await reopen(dock)).toBe('restored');
    expect(dock.getLayout().floatbox.children.length).toBe(0);
    const f = dock.find('f') as TabData;
    expect(f.parent.parent).toBe(dock.getLayout().dockbox);
    expect((dock.find('main') as PanelData).tabs.map(({id}) => id)).toEqual(['a', 'f']);
  });

  it('returns empty and does not record drag moves or whole-panel removals', async () => {
    let dock: DockLayout;
    await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'p1', tabs: [{id: 'a'}, {id: 'b'}]},
          {id: 'p2', tabs: [{id: 'c'}]},
        ]},
      }} tabs={defs(['a', 'b', 'c'])} style={style} />
    );
    await act(async () => dock.dockMove(dock.find('a') as TabData, dock.find('p2') as PanelData, 'middle'));
    await act(async () => dock.dockMove(dock.find('p1') as PanelData, null, 'remove'));
    expect(await reopen(dock)).toBe('empty');
  });

  it('reopens in LIFO order and keeps history bounded to 20 records', async () => {
    let dock: DockLayout;
    const ids = Array.from({length: 25}, (_, i) => `n${i}`);
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: ids.map((id) => ({id}))},
        ]},
      }} tabs={defs(ids)} style={style} />
    );
    for (const id of ids) {
      await clickClose(container, id);
      expect(dock.find(id)).toBeUndefined();
    }
    // Only the last 20 closes are remembered, newest first.
    for (let i = ids.length - 1; i >= ids.length - 20; --i) {
      expect(await reopen(dock)).toBe('restored');
      expect((dock.find(ids[i]) as TabData).parent.activeId).toBe(ids[i]);
    }
    expect(await reopen(dock)).toBe('empty');
  });

  it('records the saveTab reference and passes it to loadClosedTab', async () => {
    let dock: DockLayout;
    const seen: TabBase[] = [];
    const saved: TabBase[] = [];
    let loadValue: TabData | null = null;
    currentLoader = (savedTab) => {
      seen.push(savedTab);
      return loadValue;
    };
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}]},
        ]},
      }} tabs={defs(['a', 'b'])} saveTab={(tab) => {
        const ref = {id: tab.id, revision: 7};
        saved.push(ref);
        return ref;
      }} loadClosedTab={loadClosedTab} style={style} />
    );
    const savedBefore = saved.length;
    await clickClose(container, 'b');
    const ref = saved[savedBefore];
    expect(ref.id).toBe('b');
    loadValue = {id: 'b', title: 'Reloaded B', content: <div data-tab-content="b">Reloaded</div>, closable: true};
    expect(await reopen(dock)).toBe('restored');
    expect(seen[0]).toEqual(ref);
    expect(container.querySelector('[data-tab-content="b"]').textContent).toBe('Reloaded');
  });

  it('defaults to the tabs definitions when loadClosedTab is omitted', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}]},
        ]},
      }} tabs={defs(['a', 'b'])} style={style} />
    );
    await clickClose(container, 'b');
    expect(await reopen(dock)).toBe('restored');
    expect(container.querySelector('[data-tab-content="b"]')).not.toBeNull();
  });

  it('returns unavailable, keeps the record, and retries after a failed load', async () => {
    let dock: DockLayout;
    let fail = true;
    currentLoader = () => {
      if (fail) throw new Error('load failed');
      return {id: 'b', title: 'Tab B', content: <div data-tab-content="b">Content B</div>, closable: true};
    };
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}]},
        ]},
      }} tabs={defs(['a', 'b'])} loadClosedTab={loadClosedTab} style={style} />
    );
    await clickClose(container, 'b');
    expect(await reopen(dock)).toBe('unavailable');
    expect(dock.find('b')).toBeUndefined();
    fail = false;
    expect(await reopen(dock)).toBe('restored');
    expect((dock.find('b') as TabData).parent.id).toBe('panel');
  });

  it('returns unavailable for a null result or a mismatched tab id, keeping the record', async () => {
    let dock: DockLayout;
    let mode: 'null' | 'wrong' = 'null';
    currentLoader = () => mode === 'null' ? null :
      {id: 'other', title: 'Other', content: <div />, closable: true};
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}]},
        ]},
      }} tabs={defs(['a', 'b'])} loadClosedTab={loadClosedTab} style={style} />
    );
    await clickClose(container, 'b');
    expect(await reopen(dock)).toBe('unavailable');
    mode = 'wrong';
    expect(await reopen(dock)).toBe('unavailable');
    expect(dock.find('other')).toBeUndefined();
    expect(dock.find('b')).toBeUndefined();
    mode = 'wrong';
    currentLoader = () => ({id: 'b', title: 'B', content: <div />, closable: true});
    expect(await reopen(dock)).toBe('restored');
  });

  it('returns stale and discards the record when the tab is already open', async () => {
    let dock: DockLayout;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}]},
        ]},
      }} tabs={defs(['a', 'b'])} style={style} />
    );
    await clickClose(container, 'b');
    // Manual reopen through the normal docking API.
    await act(async () => dock.dockMove({id: 'b'}, dock.find('panel') as PanelData, 'middle'));
    expect(dock.find('b')).toBeDefined();
    const activeBefore = (dock.find('panel') as PanelData).activeId;
    expect(await reopen(dock)).toBe('stale');
    const panel = dock.find('panel') as PanelData;
    expect(panel.tabs.map(({id}) => id)).toEqual(['a', 'b']);
    // Reopening stale must not change selection or replace the existing tab.
    expect(panel.activeId).toBe(activeBefore);
    expect(panel.tabs.filter(({id}) => id === 'b').length).toBe(1);
    // The stale record is gone, so a second attempt is empty.
    expect(await reopen(dock)).toBe('empty');
  });

  it('reuses one load for repeated clicks and consumes only the loading record', async () => {
    let dock: DockLayout;
    const pending = deferred<TabData>();
    let calls = 0;
    currentLoader = () => {
      ++calls;
      return pending.promise;
    };
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}, {id: 'c'}]},
        ]},
      }} tabs={defs(['a', 'b', 'c'])} loadClosedTab={loadClosedTab} style={style} />
    );
    await clickClose(container, 'b');

    let first: Promise<ReopenResult>;
    let second: Promise<ReopenResult>;
    await act(async () => {
      first = dock.reopenClosedTab();
      second = dock.reopenClosedTab();
      // A newer close arrives while the first reopen is still loading.
      dock.dockMove(dock.find('c') as TabData, null, 'remove');
    });
    expect(calls).toBe(1);
    expect(first).toBe(second);

    // Move a surviving tab while the load is pending; completion uses the latest layout.
    await act(async () => dock.dockMove(dock.find('a') as TabData, dock.getLayout().dockbox, 'right'));
    let reloaded: TabData;
    await act(async () => {
      reloaded = {id: 'b', title: 'Tab B', content: <div data-tab-content="b">Content B</div>, closable: true};
      pending.resolve(reloaded);
      expect(await first).toBe('restored');
    });
    const bPanel = (dock.find('b') as TabData).parent;
    // Both surviving tabs share the same group, so the reopen appends there.
    expect(bPanel.tabs.map(({id}) => id)).toEqual(['a', 'b']);
    expect(bPanel.parent).toBe(dock.getLayout().dockbox);
    // The newer close record is still on top of the history.
    currentLoader = (savedTab) => ({
      id: String(savedTab.id), title: 'Tab C', content: <div>Content C</div>, closable: true,
    });
    expect(await reopen(dock)).toBe('restored');
    expect((dock.find('c') as TabData).parent.activeId).toBe('c');
  });

  it('returns stale if the same id is manually opened while loading', async () => {
    let dock: DockLayout;
    const pending = deferred<TabData>();
    currentLoader = () => pending.promise;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}]},
        ]},
      }} tabs={defs(['a', 'b'])} loadClosedTab={loadClosedTab} style={style} />
    );
    await clickClose(container, 'b');
    let result: Promise<ReopenResult>;
    await act(async () => {
      result = dock.reopenClosedTab();
      // Manually open the same id while the load is pending.
      dock.dockMove({id: 'b'}, dock.find('panel') as PanelData, 'middle');
    });
    await act(async () => {
      pending.resolve({id: 'b', title: 'Late B', content: <div>Late</div>, closable: true});
      expect(await result).toBe('stale');
    });
    // The late load must not add a second copy or replace the manual one.
    const panel = dock.find('panel') as PanelData;
    expect(panel.tabs.map(({id}) => id)).toEqual(['a', 'b']);
    expect(container.querySelectorAll('.dock-tab[data-node-key="b"]').length).toBe(1);
    expect(await reopen(dock)).toBe('empty');
  });

  it('becomes stale and clears history when loadLayout replaces the layout mid-load', async () => {
    let dock: DockLayout;
    const pending = deferred<TabData>();
    currentLoader = () => pending.promise;
    const container = await render(
      <DockLayout ref={(ref) => { dock = ref; }} defaultLayout={{
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}]},
        ]},
      }} tabs={defs(['a', 'b'])} loadClosedTab={loadClosedTab} style={style} />
    );
    await clickClose(container, 'b');
    // Save after the close, so the replacement layout really lacks b.
    const saved = dock.saveLayout();
    let result: Promise<ReopenResult>;
    await act(async () => {
      result = dock.reopenClosedTab();
      dock.loadLayout(saved);
    });
    await act(async () => {
      pending.resolve({id: 'b', title: 'Late B', content: <div data-tab-content="b">Late</div>, closable: true});
      expect(await result).toBe('stale');
    });
    expect(dock.find('b')).toBeUndefined();
    expect(await reopen(dock)).toBe('empty');
  });

  it.each([true, false])('lets a controlled owner accept or reject reopening (accepted=%s)', async (accepted) => {
    let dock: DockLayout;
    currentLoader = () => ({id: 'b', title: 'Tab B', content: <div data-tab-content="b">Content B</div>, closable: true});
    function Owner() {
      const [layout, setLayout] = React.useState<LayoutBase>(() => ({
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'b'}]},
        ]},
      }));
      return (
        <DockLayout ref={(ref) => { dock = ref; }} layout={layout}
                    tabs={defs(['a', 'b'])} loadClosedTab={loadClosedTab}
                    onLayoutChange={(next, id, direction) => {
                      // Accept the close, but reject the reopen proposal.
                      if (accepted || direction !== 'move') setLayout(next);
                    }} style={style} />
      );
    }
    const container = await render(<Owner />);
    await clickClose(container, 'b');
    expect(dock.find('b')).toBeUndefined();
    expect(await reopen(dock)).toBe(accepted ? 'restored' : 'unavailable');
    if (accepted) {
      expect(dock.find('b')).toBeDefined();
      expect(dock.find('b')).toBeTruthy();
    } else {
      // The record remains retryable.
      expect(dock.find('b')).toBeUndefined();
      expect(await reopen(dock)).toBe('unavailable');
    }
  });

  it('does not record a controlled removal the owner rejects', async () => {
    let dock: DockLayout;
    function Owner() {
      const [layout, setLayout] = React.useState<LayoutBase>(() => ({
        dockbox: {id: 'root', mode: 'horizontal', children: [
          {id: 'panel', tabs: [{id: 'a'}, {id: 'protect'}]},
        ]},
      }));
      return (
        <DockLayout ref={(ref) => { dock = ref; }} layout={layout} tabs={defs(['a', 'protect'])}
                    onLayoutChange={(next, id, direction) => {
                      if (id === 'protect' && direction === 'remove') return;
                      setLayout(next);
                    }} style={style} />
      );
    }
    const container = await render(<Owner />);
    await clickClose(container, 'protect');
    expect(dock.find('protect')).toBeDefined();
    expect(await reopen(dock)).toBe('empty');

    await clickClose(container, 'a');
    expect(dock.find('a')).toBeUndefined();
    expect(await reopen(dock)).toBe('restored');
    // The original panel was removed with the rejected tab, so reopen rebuilds
    // a panel rather than restoring the old empty one.
    expect((dock.find('a') as TabData).parent).toBe(dock.getLayout().dockbox.children[0]);
    expect((dock.find('a') as TabData).parent.activeId).toBe('a');
  });

  it('keeps histories and pending requests independent between two DockLayouts', async () => {
    let dock1: DockLayout;
    let dock2: DockLayout;
    const pending2 = deferred<TabData>();
    let loader2: Loader = () => pending2.promise;
    const container = await render(
      <div>
        <DockLayout ref={(ref) => { dock1 = ref; }} defaultLayout={{
          dockbox: {id: 'r1', mode: 'horizontal', children: [{id: 'p1', tabs: [{id: 'a1'}, {id: 'a2'}]}]},
        }} tabs={defs(['a1', 'a2'])} style={{...style, right: 410}} />
        <DockLayout ref={(ref) => { dock2 = ref; }} defaultLayout={{
          dockbox: {id: 'r2', mode: 'horizontal', children: [{id: 'p2', tabs: [{id: 'b1'}]}]},
        }} tabs={defs(['b1'])} loadClosedTab={(saved) => loader2(saved)} style={{...style, left: 410}} />
      </div>
    );
    // Close b1 in the second layout and start a slow reopen there.
    const close2 = container.querySelector('.dock-tab[data-node-key="b1"] .dock-tab-close-btn');
    await act(async () => page.elementLocator(close2 as HTMLElement).click());
    let pendingResult: Promise<ReopenResult>;
    await act(async () => {
      pendingResult = dock2.reopenClosedTab();
      dock1.dockMove(dock1.find('a1') as TabData, null, 'remove');
    });
    expect(await reopen(dock1)).toBe('restored');
    await act(async () => {
      pending2.resolve({id: 'b1', title: 'B1', content: <div>B1</div>, closable: true});
      expect(await pendingResult).toBe('restored');
    });
    expect(dock2.find('b1')).toBeDefined();
    // Layout 1 history is unaffected by layout 2's activity.
    expect(await reopen(dock1)).toBe('empty');
  });
});
