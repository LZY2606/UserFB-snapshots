/**
 * DockLayout component and its configuration callbacks.
 * @module
 */
import * as React from "react";
import * as ReactDOM from "react-dom";
import debounce from 'lodash/debounce';
import {
  BoxData,
  ColumnState,
  defaultGroup,
  DockContext,
  DockContextProvider,
  DockMode,
  DropDirection,
  FloatPosition,
  LayoutBase,
  LayoutData,
  LayoutSize,
  PanelBase,
  PanelData,
  SideColumns,
  placeHolderGroup,
  placeHolderStyle,
  TabBase,
  TabData,
  TabDefinitions,
  TabGroup,
  TabPaneCache
} from "./DockData";
import * as Columns from './SideColumns';
import {DockBox} from "./DockBox";
import {FloatBox} from "./FloatBox";
import {DockPanel} from "./DockPanel";
import * as Algorithm from "./Algorithm";
import * as Serializer from "./Serializer";
import * as DragManager from "./dragdrop/DragManager";
import {MaxBox} from "./MaxBox";
import {WindowBox} from "./WindowBox";

/** DockLayout configuration, tab definitions and persistence callbacks. */
export interface LayoutProps {
  /**
   * Shared drag scope. Layouts with the same id allow tabs and panels to move between them.
   */
  dockId?: string;

  /**
   * Initial uncontrolled layout. Tabs may be `{id}` references resolved by
   * {@link tabs} or {@link loadTab}, or full inline {@link TabData} definitions.
   */
  defaultLayout?: LayoutBase;

  /**
   * Controlled layout. Accept changes by supplying {@link onLayoutChange} and updating this prop.
   */
  layout?: LayoutBase;

  /**
   * Tab definitions keyed by id. The key supplies the tab's id.
   * Replace this object to update titles and content independently of layout.
   * Definitions are copied into the runtime layout; closing a tab does not remove its definition.
   */
  tabs?: TabDefinitions;

  /** Collapse and accordion controls for the outer columns of a horizontal dock layout. */
  sideColumns?: SideColumns;

  /**
   * Tab style and behavior options keyed by group name.
   */
  groups?: {[key: string]: TabGroup};

  /**
   * Called after a user action or layout API change; `loadLayout` does not call it.
   * @param newLayout Saved layout; assign to {@link layout} for controlled use.
   * @param currentTabId Tab involved in the change, when available.
   * @param direction Docking command or change reason.
   */
  onLayoutChange?(newLayout: LayoutBase, currentTabId?: string, direction?: DropDirection): void;

  /**
   * Drop targeting: `default` shows direction buttons; `edge` uses pointer distance from panel edges.
   * Edge mode does not dock floating panels by their headers. Defaults to `default`.
   */
  dropMode?: 'default' | 'edge';

  /**
   * Serialize a tab. The default result is `{id: tab.id}`.
   * @param tab Runtime tab definition.
   * @returns Serializable reference containing a unique id.
   */
  saveTab?(tab: TabData): TabBase;

  /**
   * Resolve tabs missing from {@link tabs}. Without a loader, inline definitions
   * and definitions in {@link defaultLayout} are used.
   * @param tab Saved tab reference, including fields returned by {@link saveTab}.
   * @returns Full tab definition, or null to skip an unavailable tab.
   */
  loadTab?(tab: TabBase): TabData | null;

  /**
   * Resolve a tab for {@link DockLayout.reopenClosedTab}. Receives the reference
   * produced by {@link saveTab} when the tab was closed, and may load content
   * asynchronously. When omitted, `tabs` and `loadTab` are used.
   * @param savedTab Saved tab reference captured at close time.
   * @returns Full tab definition, null when unavailable, or a promise of either.
   */
  loadClosedTab?(savedTab: TabBase): TabData | null | Promise<TabData | null>;

  /**
   * Add application data to a saved panel by mutating it.
   * @param savedPanel Serialized panel to modify.
   * @param panel Original runtime panel.
   */
  afterPanelSaved?(savedPanel: PanelBase, panel: PanelData): void;

  /**
   * Restore application data by mutating the loaded panel.
   * Added tabs must be full definitions; `loadTab` is not called again.
   * @param savedPanel Serialized panel containing application data.
   * @param loadedPanel Resolved panel to modify; set its group explicitly if it has no tabs.
   */
  afterPanelLoaded?(savedPanel: PanelBase, loadedPanel: PanelData): void;

  /** CSS styles for the layout container, including its position and size. */
  style?: React.CSSProperties;

  /**
   * Render maximized panels in this DOM element or element id instead of the layout container.
   */
  maximizeTo?: string | HTMLElement;
}

/** Result of {@link DockLayout.reopenClosedTab}. */
export type ReopenResult = 'restored' | 'unavailable' | 'stale' | 'empty';

/** A box saved on the close path, used to find a surviving adjacent subtree later. */
interface ClosedTabAnchorBox {
  /** Child index of the closed panel/subtree in this box, at close time. */
  index: number;
  /** Orientation of the box, which determines the split direction to recreate. */
  mode: DockMode;
  /** Ids of siblings before the closed child, nearest first. */
  left: string[];
  /** Ids of siblings after the closed child, nearest first. */
  right: string[];
}

/** One closed-tab record. */
interface ClosedTabRecord {
  /** Saved tab reference produced by `saveTab` at close time. */
  savedTab: TabBase;
  /** Id used to detect a tab that is already open again. */
  id: string;
  /** Panel id where the tab was closed. */
  panelId: string;
  /** Id of the tab's right neighbor in the closed panel, when any. */
  rightId: string;
  /** Id of the tab's left neighbor in the closed panel, when any. */
  leftId: string;
  /** Whether the tab was closed in the docked layout. */
  docked: boolean;
  /** Group name of the closed tab. */
  group: string;
  /** Box path from the closed panel toward the root, nearest first. */
  anchors: ClosedTabAnchorBox[];
}

/** In-flight reopen request, shared by repeated calls while loading. */
interface ClosedTabRequest {
  record: ClosedTabRecord;
  promise: Promise<ReopenResult>;
  /** Settles the promise once; later loader results are ignored. */
  settle(result: ReopenResult): void;
  /** Set when the request becomes stale; late loads must not insert. */
  stale: boolean;
  settled: boolean;
}

interface LayoutState {
  layout: LayoutData;
  tabs?: LayoutProps['tabs'];
  tabDefinitions?: TabDefinitions;
  /** @ignore */
  dropRect?: {left: number, width: number, top: number, height: number, element: HTMLElement, source?: any, direction?: DropDirection};
  /** @ignore */
  floatAnchorRect?: FloatPosition;
}

class DockPortalManager extends React.PureComponent<LayoutProps, LayoutState> {
  /** @ignore */
  _caches = new Map<string, TabPaneCache>();

  /** @ignore */
  _pendingDestroy: any;

  /** @ignore */
  _isMounted = false;

  /** @ignore */
  destroyRemovedPane = () => {
    this._pendingDestroy = null;
    let cacheRemoved = false;
    for (let [id, cache] of this._caches) {
      if (cache.owner == null) {
        this._caches.delete(id);
        cacheRemoved = true;
      }
    }
    if (cacheRemoved && this._isMounted) {
      this.forceUpdate();
    }
  };


  /** @ignore */
  getTabCache(id: string, owner: any): TabPaneCache {
    let cache = this._caches.get(id);
    if (!cache) {
      let div = document.createElement('div');
      div.className = 'dock-pane-cache';
      cache = {div, id, owner};
      this._caches.set(id, cache);
    } else {
      cache.owner = owner;
    }

    return cache;
  }

  /** @ignore */
  removeTabCache(id: string, owner: any): void {
    let cache = this._caches.get(id);
    if (cache && cache.owner === owner) {
      cache.owner = null;
      if (!this._pendingDestroy) {
        // it could be reused by another component, so let's wait
        this._pendingDestroy = setTimeout(this.destroyRemovedPane, 1);
      }
    }
  }

  /** @ignore */
  updateTabCache(id: string, children: React.ReactNode): void {
    let cache = this._caches.get(id);
    if (cache) {
      cache.portal = ReactDOM.createPortal(children, cache.div, cache.id);
      this.forceUpdate();
    }
  }
}

/** Docking layout component. Use a ref for tab moves, updates and layout persistence. */
export class DockLayout extends DockPortalManager implements DockContext {
  /** @ignore */
  _ref: HTMLDivElement;

  /** Close history, most recent last. Bounded to 20 records. */
  private _closedTabs: ClosedTabRecord[] = [];

  /** Removals waiting for the pending React update to confirm they really happened. */
  private _pendingCloses: ClosedTabRecord[] = [];

  /** In-flight reopen request, shared by repeated calls while it loads. */
  private _pendingReopen: ClosedTabRequest = null;

  /** Proposal waiting for controlled acceptance/rejection in the next update. */
  private _pendingProposal: {record: ClosedTabRecord, request: ClosedTabRequest} = null;

  /** Saved layout most recently passed to onLayoutChange. */
  private _lastProposal: LayoutBase = null;

  /** @ignore */
  getRef = (r: HTMLDivElement) => {
    this._ref = r;
  };

  /** @ignore */
  getRootElement() {
    return this._ref;
  }

  /** @ignore */
  prepareInitData(data: LayoutBase, tabDefinitions?: TabDefinitions): LayoutData {
    if (!this.props.tabs) {
      return Algorithm.fixLayoutData({...data} as LayoutData, this.props.groups, this.props.loadTab);
    }
    return DockLayout.loadLayoutData(data, {...this.props, afterPanelLoaded: undefined}, 0, 0, tabDefinitions);
  }

  /** @ignore */
  resolveTab = (tab: TabBase): TabData | null => {
    if ('title' in tab && 'content' in tab) {
      return tab as TabData;
    }
    return this.find(tab.id, Algorithm.Filter.AnyTab) as TabData ||
      Serializer.loadTabData(tab, this.state.tabDefinitions, this.props.loadTab);
  };

  /** @ignore */
  getDockId(): any {
    return this.props.dockId || this;
  }

  /** @inheritDoc */
  getGroup(name: string) {
    if (name) {
      let {groups} = this.props;
      if (groups && name in groups) {
        return groups[name];
      }
      if (name === placeHolderStyle) {
        return placeHolderGroup;
      }
    }
    return defaultGroup;
  }

  /** @ignore */
  canDock(target: TabData | PanelData | BoxData, direction: DropDirection) {
    return Columns.canDock(this.getLayout(), this.props.sideColumns, target, direction);
  }

  /** @ignore */
  onColumnChange(columnId: string, state: ColumnState, tab?: TabData) {
    let layout = this.getLayout();
    const views = this.getColumnViews(layout);
    const view = views && Array.from(views.values()).find((item) => item.column.id === columnId);
    if (!view) return;
    if (tab) {
      tab = this.find(tab.id, Algorithm.Filter.AnyTab) as TabData;
      if (!tab || !view.panels.includes(tab.parent)) return;
      const panel = tab.parent;
      if (panel.activeId !== tab.id) layout = Algorithm.replacePanel(layout, panel, {
        ...panel, tabs: panel.tabs.map((item) => ({...item})), activeId: tab.id,
      });
    }
    const columns: LayoutBase['columns'] = Object.assign(Object.create(null), layout.columns);
    const next = {...columns[columnId], ...state};
    if (next.collapsed || next.activePanelId) columns[columnId] = next;
    else delete columns[columnId];
    layout = {...layout, columns: Object.keys(columns).length ? columns : undefined};
    Algorithm.clearObjectCache();
    this.changeLayout(layout, tab?.id, 'collapsed' in state ? 'collapse' : 'accordion');
  }

  /** @ignore
   * Capture the information needed to reopen a tab at the moment it is closed.
   */
  private createClosedTabRecord(tab: TabData, layout: LayoutData): ClosedTabRecord {
    const panel = tab.parent;
    let leftId: string;
    let rightId: string;
    let anchors: ClosedTabAnchorBox[] = [];
    let docked = false;
    if (panel) {
      const pos = panel.tabs.indexOf(tab);
      leftId = pos > 0 ? panel.tabs[pos - 1].id : undefined;
      rightId = pos >= 0 && pos < panel.tabs.length - 1 ? panel.tabs[pos + 1].id : undefined;
      docked = !!(panel.parent && (panel.parent.mode === 'horizontal' || panel.parent.mode === 'vertical'));
      // Walk from the panel's box toward the root, recording each box's siblings.
      // The root dockbox is included: its other children are the top-level anchors.
      let box = docked ? panel.parent : null;
      let index = box ? box.children.indexOf(panel) : -1;
      while (box && box.mode !== 'float' && box.mode !== 'window' && box.mode !== 'maximize') {
        if (index < 0) {
          break;
        }
        const left: string[] = [];
        const right: string[] = [];
        for (let i = index - 1; i >= 0; --i) {
          const child = box.children[i];
          if (child.id) left.push(child.id);
        }
        for (let i = index + 1; i < box.children.length; ++i) {
          const child = box.children[i];
          if (child.id) right.push(child.id);
        }
        anchors.push({index, mode: box.mode, left, right});
        if (box === layout.dockbox) {
          break;
        }
        const child = box;
        box = box.parent;
        index = box ? box.children.indexOf(child) : -1;
      }
    }
    return {
      savedTab: this.props.saveTab ? this.props.saveTab(tab) : {id: tab.id},
      id: tab.id,
      panelId: panel?.id,
      leftId,
      rightId,
      docked,
      group: tab.group,
      anchors,
    };
  }

  /** @ignore
   * Commit a close record immediately before the layout change that removes it.
   */
  private queueCloseRecord(record: ClosedTabRecord) {
    this._pendingCloses.push(record);
    // Keep the queue bounded independently of the history.
    if (this._pendingCloses.length > 40) {
      this._pendingCloses.shift();
    }
  }

  /** @ignore
   * Called after a removal layout change. Records are committed only when the
   * tab is actually gone, so rejected controlled removals never enter the history.
   */
  private commitCloseRecords() {
    if (!this._pendingCloses.length) return;
    const pending = this._pendingCloses;
    this._pendingCloses = [];
    let changed = false;
    for (const record of pending) {
      if (record.id != null && !this.find(record.id, Algorithm.Filter.AnyTab)) {
        this.pushClosedTab(record);
        changed = true;
      }
    }
    if (changed) {
      this.reconcilePendingReopen();
    }
  }

  /** @ignore */
  private pushClosedTab(record: ClosedTabRecord) {
    // A newer close of the same id supersedes the older record.
    this._closedTabs = this._closedTabs.filter((item) => item.id !== record.id);
    this._closedTabs.push(record);
    if (this._closedTabs.length > 20) {
      this._closedTabs.splice(0, this._closedTabs.length - 20);
    }
  }

  /** @ignore
   * Drop a closed record, for example when its tab is opened again manually.
   */
  private forgetClosedTab(id: string) {
    if (id == null) return;
    this._closedTabs = this._closedTabs.filter((record) => record.id !== id);
  }

  /** @ignore
   * A pending reopen becomes stale if its tab is now open, or if the record was
   * dropped from history (for example by a newer close of the same id).
   */
  private reconcilePendingReopen() {
    const request = this._pendingReopen;
    if (!request) return;
    if (this.find(request.record.id, Algorithm.Filter.AnyTab) ||
      !this._closedTabs.includes(request.record)) {
      this.forgetClosedTab(request.record.id);
      this.discardPendingReopen();
    }
  }

  /** @ignore
   * Drop all reopen state. `clearHistory` also forgets close records, as
   * loadLayout, external layout replacement and unmount do.
   */
  private discardPendingReopen(clearHistory = false) {
    const request = this._pendingReopen;
    if (request) {
      request.stale = true;
      this._pendingReopen = null;
      this.settleRequest(request, 'stale');
    }
    const proposal = this._pendingProposal;
    if (proposal) {
      proposal.request.stale = true;
      this._pendingProposal = null;
      this.settleRequest(proposal.request, 'stale');
    }
    if (clearHistory) {
      this._closedTabs = [];
      this._pendingCloses = [];
    }
  }

  /** @ignore */
  private settleRequest(request: ClosedTabRequest, result: ReopenResult) {
    if (request.settled) return;
    request.settled = true;
    request.settle(result);
  }

  /** @ignore
   * Consume a record only if it is still the top of the history.
   */
  private consumeClosedRecord(record: ClosedTabRecord): boolean {
    const index = this._closedTabs.indexOf(record);
    if (index < 0) {
      return false;
    }
    this._closedTabs.splice(index, 1);
    return true;
  }

  /** @ignore
   * Find where to put a reopened tab in the current layout.
   * Returns the target panel plus the tab insertion index, or a split target.
   */
  private locateReopenTarget(record: ClosedTabRecord): {
    kind: 'panel', panel: PanelData, index: number
  } | {
    kind: 'split', sibling: PanelData | BoxData, direction: DropDirection
  } | {
    kind: 'append'
  } {
    const layout = this.getLayout();
    if (!record.docked) {
      // Tabs closed in floating, maximized or separate-window panels always
      // fall back into the main layout; no independent window is recreated.
      return this.locateDockedFallback(layout, record);
    }
    // 1. The original panel survives: prefer the tab's current right neighbor
    //    in that panel, then its current left neighbor, otherwise append to it.
    const originalPanel = record.panelId ? Algorithm.find(layout, record.panelId, Algorithm.Filter.AnyPanel) as PanelData : undefined;
    if (originalPanel && Array.isArray(originalPanel.tabs)) {
      const rightTab = record.rightId ? (Algorithm.find(layout, record.rightId, Algorithm.Filter.AnyTab) as TabData) : undefined;
      if (rightTab && rightTab.parent === originalPanel) {
        const index = originalPanel.tabs.indexOf(rightTab);
        if (index >= 0) {
          return {kind: 'panel', panel: originalPanel, index};
        }
      }
      const leftTab = record.leftId ? (Algorithm.find(layout, record.leftId, Algorithm.Filter.AnyTab) as TabData) : undefined;
      if (leftTab && leftTab.parent === originalPanel) {
        const index = originalPanel.tabs.indexOf(leftTab);
        if (index >= 0) {
          return {kind: 'panel', panel: originalPanel, index: index + 1};
        }
      }
      // No recorded neighbor survives in the panel; append to the panel.
      return {kind: 'panel', panel: originalPanel, index: originalPanel.tabs.length};
    }
    // 2. The original panel was merged away: walk the recorded box path outward
    //    and use the first surviving adjacent subtree, trying the right side
    //    before the left. A right sibling keeps the reopened panel on its left,
    //    a left sibling keeps it on its right.
    for (const anchor of record.anchors) {
      for (const id of anchor.right) {
        const sibling = Algorithm.find(layout, id, Algorithm.Filter.All & ~Algorithm.Filter.Tab) as PanelData | BoxData;
        if (sibling && sibling.parent && this.isInDockbox(layout, sibling)) {
          // The reopened panel goes before the right neighbor in the same box.
          return {kind: 'split', sibling, direction: this.anchorDirection(anchor.mode, false)};
        }
      }
      for (const id of anchor.left) {
        const sibling = Algorithm.find(layout, id, Algorithm.Filter.All & ~Algorithm.Filter.Tab) as PanelData | BoxData;
        if (sibling && sibling.parent && this.isInDockbox(layout, sibling)) {
          // The reopened panel goes after the left neighbor in the same box.
          return {kind: 'split', sibling, direction: this.anchorDirection(anchor.mode, true)};
        }
      }
    }
    // 3. No anchor survived: append to the first panel of the same group.
    const firstSameGroup = this.findFirstDockedPanel(layout, record.group, true);
    if (firstSameGroup) {
      return {kind: 'panel', panel: firstSameGroup, index: firstSameGroup.tabs.length};
    }
    // 4. Otherwise append to the dockbox.
    return {kind: 'append'};
  }

  /** @ignore
   * Fallback for tabs closed outside the docked layout: first panel of the same
   * group, else the first ungrouped panel, else a new panel at the dockbox end.
   */
  private locateDockedFallback(layout: LayoutData, record: ClosedTabRecord): {
    kind: 'panel', panel: PanelData, index: number
  } | {
    kind: 'append'
  } {
    let groupPanel = this.findFirstDockedPanel(layout, record.group, true);
    if (groupPanel) {
      return {kind: 'panel', panel: groupPanel, index: groupPanel.tabs.length};
    }
    return {kind: 'append'};
  }

  /** @ignore
   * Split direction that places a new panel on the recorded side of a sibling,
   * recreating the box orientation used at close time.
   */
  private anchorDirection(mode: DockMode, after: boolean): DropDirection {
    if (mode === 'vertical') {
      return after ? 'bottom' : 'top';
    }
    return after ? 'right' : 'left';
  }

  /** @ignore */
  private isInDockbox(layout: LayoutData, item: PanelData | BoxData): boolean {
    let current: PanelData | BoxData = item;
    while (current.parent) {
      current = current.parent;
    }
    return current === layout.dockbox;
  }

  /** @ignore
   * First docked panel of the requested group, or the first ungrouped panel
   * when `group` is undefined.
   */
  private findFirstDockedPanel(layout: LayoutData, group: string, docked: boolean): PanelData {
    let exact: PanelData;
    let ungrouped: PanelData;
    function walk(box: BoxData) {
      for (const child of box.children) {
        if ('tabs' in child) {
          if (child.tabs.length) {
            if (group === undefined) {
              if (!child.group && !ungrouped) {
                ungrouped = child;
              }
            } else if (child.group === group && !exact) {
              exact = child;
            }
          }
        } else if ('children' in child) {
          walk(child);
        }
      }
    }
    walk(layout.dockbox);
    return group === undefined ? ungrouped : exact;
  }

  /** @ignore
   * Apply a reopened tab to the layout. Returns the new layout.
   */
  private placeReopenedTab(layout: LayoutData, record: ClosedTabRecord, tab: TabData): LayoutData {
    const target = this.locateReopenTarget(record);
    if (target.kind === 'panel') {
      return Algorithm.insertTabIntoPanel(layout, target.panel, tab, target.index);
    }
    if (target.kind === 'split') {
      const newPanel: PanelData = {tabs: [tab], group: tab.group || record.group, activeId: tab.id};
      tab.parent = newPanel;
      return Algorithm.dockPanelToSibling(layout, newPanel, target.sibling, target.direction);
    }
    const newPanel: PanelData = {tabs: [tab], group: tab.group || record.group, activeId: tab.id};
    tab.parent = newPanel;
    return Algorithm.appendPanelToDockbox(layout, newPanel);
  }

  /** @ignore */
  private async resolveClosedTab(record: ClosedTabRecord): Promise<TabData | null> {
    const {loadClosedTab} = this.props;
    try {
      if (loadClosedTab) {
        return await loadClosedTab(record.savedTab);
      }
      // Default to the same resolution used by loadTab and tabs definitions.
      return Serializer.loadTabData(record.savedTab, this.state.tabDefinitions, this.props.loadTab, record.savedTab);
    } catch (e) {
      return null;
    }
  }

  /** @ignore
   * Apply a successfully loaded tab, then consume the record. When controlled,
   * only propose; the record is consumed after the owner accepts.
   */
  private applyReopenedTab(request: ClosedTabRequest, tab: TabData) {
    const {record} = request;
    if (tab.id !== record.id) {
      // A loader that returns a different tab cannot restore this record.
      this._pendingReopen = null;
      this.settleRequest(request, 'unavailable');
      return;
    }
    if (this.find(tab.id, Algorithm.Filter.AnyTab)) {
      this.discardPendingReopen();
      return;
    }
    let layout = this.getLayout();
    layout = this.placeReopenedTab(layout, record, tab);
    layout = Algorithm.fixLayoutData(layout, this.props.groups);

    if (!this.props.layout) {
      // Uncontrolled: consume immediately.
      if (!this.consumeClosedRecord(record)) {
        this._pendingReopen = null;
        this.settleRequest(request, 'stale');
        return;
      }
      this._pendingReopen = null;
      this.settleRequest(request, 'restored');
      this.changeLayout(layout, tab.id, 'move');
    } else {
      // Controlled: propose and wait for the update to be accepted or rejected.
      this._pendingReopen = null;
      this._pendingProposal = {record, request};
      this.changeLayout(layout, tab.id, 'move');
    }
  }

  /**
   * Reopen the most recently closed tab, loading its content through
   * {@link LayoutProps.loadClosedTab}, {@link LayoutProps.loadTab} or {@link LayoutProps.tabs}.
   * Closing a tab unloads its content; reopening lets the application load it again.
   * @returns `restored` when reopened, `unavailable` when it could not be loaded
   * (the record remains retryable), `stale` when the layout was replaced or the
   * tab is already open, or `empty` when there is no close history.
   */
  reopenClosedTab(): Promise<ReopenResult> {
    const request = this._pendingReopen;
    if (request) {
      // Reuse the in-flight request and its single load.
      return request.promise;
    }
    if (this._pendingProposal) {
      // A controlled proposal is waiting for the owner's acceptance.
      return this._pendingProposal.request.promise;
    }
    if (!this._closedTabs.length) {
      return Promise.resolve('empty');
    }
    const record = this._closedTabs[this._closedTabs.length - 1];
    if (this.find(record.id, Algorithm.Filter.AnyTab)) {
      // The tab is already open; discard the stale record without touching it.
      this.forgetClosedTab(record.id);
      return Promise.resolve('stale');
    }
    let settleResolve: (result: ReopenResult) => void;
    const promise = new Promise<ReopenResult>((resolve) => {
      settleResolve = resolve;
    });
    const newRequest: ClosedTabRequest = {
      record,
      promise,
      settle: settleResolve,
      stale: false,
      settled: false,
    };
    this._pendingReopen = newRequest;

    // Asynchronous or synchronous, resolve on a microtask so the caller always
    // observes a promise and the layout stays responsive during loading.
    this.resolveClosedTab(record).then(
      (tab) => {
        if (!newRequest.stale && this._pendingReopen === newRequest) {
          this.onClosedTabLoaded(newRequest, tab);
        }
      },
      () => {
        if (!newRequest.stale && this._pendingReopen === newRequest) {
          this._pendingReopen = null;
          this.settleRequest(newRequest, 'unavailable');
        }
      }
    );
    return promise;
  }

  /** @ignore */
  private onClosedTabLoaded(request: ClosedTabRequest, tab: TabData | null) {
    if (request.stale || this._pendingReopen !== request) {
      return;
    }
    if (tab && tab.id == null) {
      // A definition without an id cannot be matched to the closed record.
      tab = {...tab, id: request.record.id};
    }
    if (!tab) {
      this._pendingReopen = null;
      this.settleRequest(request, 'unavailable');
      return;
    }
    if (this.find(request.record.id, Algorithm.Filter.AnyTab)) {
      // Already open again; drop the record and the request.
      this.forgetClosedTab(request.record.id);
      this.discardPendingReopen();
      return;
    }
    this.applyReopenedTab(request, tab);
  }

  /** @inheritDoc */
  dockMove(
    sourceData: TabBase | PanelBase,
    target: string | TabData | PanelData | BoxData | null,
    direction: DropDirection,
    floatPosition?: FloatPosition
  ) {
    if (this.props.sideColumns && (direction === 'left' || direction === 'right' || direction === 'top' || direction === 'bottom')) {
      const dropTarget = typeof target === 'string' ? this.find(target, Algorithm.Filter.All) : target;
      if (!this.canDock(dropTarget, direction)) {
        this.onDragStateChange(false);
        return;
      }
    }
    let source = sourceData as TabData | PanelData;
    if ('tabs' in sourceData) {
      let panel = sourceData as PanelBase;
      if (!(panel as PanelData).parent && panel.tabs.some((tab) => !('title' in tab && 'content' in tab))) {
        source = {...panel, tabs: panel.tabs.map(this.resolveTab).filter(Boolean)};
      }
    } else {
      source = this.resolveTab(sourceData as TabBase);
      if (!source) {
        return;
      }
    }
    let layout = this.getLayout();
    // Only a single tab closed through the close control (`dockMove(tab, null,
    // 'remove')`) enters the reopen history. Dragging and whole-panel removal do not.
    let closeRecord: ClosedTabRecord;
    if (direction === 'remove' && target == null && !('tabs' in sourceData) && (source as TabData).parent) {
      closeRecord = this.createClosedTabRecord(source as TabData, layout);
    }
    if (direction === 'maximize') {
      layout = Algorithm.maximize(layout, source);
      this.panelToFocus = source.id;
    } else if (direction === 'front') {
      layout = Algorithm.moveToFront(layout, source);
    } else {
      layout = Algorithm.removeFromLayout(layout, source);
    }

    if (typeof target === 'string') {
      target = this.find(target, Algorithm.Filter.All);
    } else {
      target = Algorithm.getUpdatedObject(target); // target might change during removeTab
    }

    if (direction === 'float') {
      let newPanel = Algorithm.converToPanel(source);
      newPanel.z = Algorithm.nextZIndex(null);
      if (this.state.dropRect || floatPosition) {
        layout = Algorithm.floatPanel(layout, newPanel, this.state.dropRect || floatPosition);
      } else {
        layout = Algorithm.floatPanel(layout, newPanel);
        if (this._ref) {
          layout = Algorithm.fixFloatPanelPos(layout, this._ref.offsetWidth, this._ref.offsetHeight);
        }
      }
    } else if (direction === 'new-window') {
      let newPanel = Algorithm.converToPanel(source);
      layout = Algorithm.panelToWindow(layout, newPanel);
    } else if (target) {
      if ('tabs' in (target as PanelData)) {
        // panel target
        if (direction === 'middle') {
          layout = Algorithm.addTabToPanel(layout, source, target as PanelData);
        } else {
          let newPanel = Algorithm.converToPanel(source);
          layout = Algorithm.dockPanelToPanel(layout, newPanel, target as PanelData, direction);
        }

      } else if ('children' in (target as BoxData)) {
        // box target
        let newPanel = Algorithm.converToPanel(source);
        layout = Algorithm.dockPanelToBox(layout, newPanel, target as BoxData, direction);
      } else {
        // tab target
        layout = Algorithm.addNextToTab(layout, source, target as TabData, direction);
      }
    }
    if (layout !== this.getLayout()) {
      layout = Algorithm.fixLayoutData(layout, this.props.groups);
      const currentTabId: string = source.hasOwnProperty('tabs') ? (source as PanelData).activeId : (source as TabData).id;
      this.changeLayout(layout, currentTabId, direction);
    }
    if (closeRecord) {
      this.queueCloseRecord(closeRecord);
      // Uncontrolled removals are already applied; controlled ones wait for the owner.
      if (!this.props.layout) {
        this.commitCloseRecords();
      }
    } else if (direction !== 'float' && direction !== 'front' && direction !== 'maximize' && direction !== 'new-window') {
      // A tab may have been opened manually; a matching pending reopen is stale.
      this.reconcilePendingReopen();
    }
    this.onDragStateChange(false);
  }

  /** @inheritDoc */
  find(id: string | ((item: PanelData | TabData | BoxData) => boolean), filter?: Algorithm.Filter): PanelData | TabData | BoxData | undefined {
    return Algorithm.find(this.getLayout(), id, filter);
  }

  /** @ignore */
  getLayoutSize(): LayoutSize {
    if (this._ref) {
      return {width: this._ref.offsetWidth, height: this._ref.offsetHeight};
    }
    return {width: 0, height: 0};
  }

  /** @inheritDoc */
  updateTab(id: string, newTab: TabBase | null, makeActive: boolean = true): boolean {
    let tab = this.find(id, Algorithm.Filter.AnyTab) as TabData;
    if (!tab) {
      return false;
    }
    let panelData = tab.parent;
    let idx = panelData.tabs.indexOf(tab);
    if (idx >= 0) {
      let layout = this.getLayout();
      let constraintsChanged = false;
      if (newTab) {
        let resolvedTab = 'content' in newTab && 'title' in newTab ? newTab as TabData :
          Serializer.loadTabData(newTab, this.state.tabDefinitions, this.props.loadTab);
        if (!resolvedTab) {
          return false;
        }
        let tabs = panelData.tabs.concat();
        tabs[idx] = resolvedTab;
        let activeId = makeActive ? resolvedTab.id : panelData.activeId;
        if (!makeActive && activeId === id && resolvedTab.id !== id) activeId = tabs[0].id;
        layout = Algorithm.replacePanel(layout, panelData, {...panelData, tabs, activeId});
        constraintsChanged = tab.minWidth !== resolvedTab.minWidth || tab.minHeight !== resolvedTab.minHeight || tab.group !== resolvedTab.group;
      } else if (makeActive && panelData.activeId !== id) {
        layout = Algorithm.replacePanel(layout, panelData, {...panelData, activeId: id});
      }

      if (constraintsChanged) layout = Algorithm.fixLayoutData(layout, this.props.groups);
      else Algorithm.clearObjectCache();
      this.changeLayout(layout, newTab?.id ?? id, 'update');
      return true;
    }
  }

  /** @inheritDoc */
  navigateToPanel(fromElement?: HTMLElement, direction?: string) {
    if (!direction) {
      if (!fromElement) {
        fromElement = this._ref.querySelector('.dock-tab-active>.dock-tab-btn');
      }
      fromElement.focus();
      return;
    }
    let targetTab: HTMLElement;
    // use panel rect when move left/right, and use tabbar rect for up/down
    let selector = (direction === 'ArrowUp' || direction === 'ArrowDown') ?
      '.dock>.dock-bar' : '.dock-box>.dock-panel';
    let panels = Array.from(this._ref.querySelectorAll(selector));

    let currentPanel = panels.find((panel) => panel.contains(fromElement));
    let currentRect = currentPanel.getBoundingClientRect();
    let matches: any[] = [];
    for (let panel of panels) {
      if (panel !== currentPanel) {
        let rect = panel.getBoundingClientRect();
        let distance = Algorithm.findNearestPanel(currentRect, rect, direction);
        if (distance >= 0) {
          matches.push({panel, rect, distance});
        }
      }
    }
    matches.sort((a, b) => a.distance - b.distance);
    for (let match of matches) {
      targetTab = match.panel.querySelector('.dock-tab-active>.dock-tab-btn');
      if (targetTab) {
        break;
      }
    }

    if (targetTab) {
      targetTab.focus();
    }
  }

  /**
   * Create a layout with either `defaultLayout` or `layout`.
   * @param props Layout configuration.
   */
  constructor(props: LayoutProps) {
    super(props);
    let {layout, defaultLayout, tabs} = props;
    if (!layout && !defaultLayout) {
      throw new Error('DockLayout requires layout or defaultLayout.');
    }

    let tabDefinitions = Serializer.createTabCache(tabs);
    this.state = {
      layout: layout ? DockLayout.loadLayoutData(layout, props, 0, 0, tabDefinitions) :
        this.prepareInitData(defaultLayout, tabDefinitions),
      tabs,
      tabDefinitions,
      dropRect: null,
    };
  }

  /** @ignore */
  onDragStateChange = (draggingScope: any) => {
    if (draggingScope == null) {
      DockPanel.droppingPanel = null;
      this.setState({dropRect: null, floatAnchorRect: null});
    }
  };

  /** @ignore */
  useEdgeDrop() {
    return this.props.dropMode === 'edge';
  }

  /** @ignore */
  setFloatAnchorRect(panel: PanelData) {
    let candidate = {...panel};
    let {width, height} = this.getLayoutSize();
    Algorithm.anchorFloatPanel(candidate, width, height);
    let floatAnchorRect = candidate.floatAnchor ? {
      left: panel.x, top: panel.y,
      width: panel.w + (candidate.floatAnchor.right ?? 0),
      height: panel.h + (candidate.floatAnchor.bottom ?? 0),
    } : null;
    this.setState({floatAnchorRect});
  }

  /** @ignore */
  setDropRect(element: HTMLElement, direction?: DropDirection, source?: any, event?: {clientX: number, clientY: number}, panelSize: [number, number] = [300, 300]) {
    let {dropRect} = this.state;
    if (dropRect) {
      if (direction === 'remove') {
        this.setState((oldStates) => {
          if (oldStates.dropRect && oldStates.dropRect.source === source) {
            return {dropRect: null};
          }
          return {};
        });
        return;
      } else if (dropRect.element === element && dropRect.direction === direction && direction !== 'float') {
        // skip duplicated update except for float dragging
        return;
      }
    }
    if (!element) {
      this.setState({dropRect: null});
      return;
    }
    let layoutRect = this._ref.getBoundingClientRect();
    let scaleX = this._ref.offsetWidth / layoutRect.width;
    let scaleY = this._ref.offsetHeight / layoutRect.height;

    let elemRect = element.getBoundingClientRect();
    let left = (elemRect.left - layoutRect.left) * scaleX;
    let top = (elemRect.top - layoutRect.top) * scaleY;
    let width = elemRect.width * scaleX;
    let height = elemRect.height * scaleY;

    let ratio = 0.5;
    if (element.classList.contains('dock-box')) {
      ratio = 0.3;
    }
    switch (direction) {
      case 'float': {
        let x = (event.clientX - layoutRect.left) * scaleX;
        let y = (event.clientY - layoutRect.top) * scaleY;
        top = y - 15;
        width = panelSize[0];
        height = panelSize[1];
        left = x - (width >> 1);
        break;
      }
      case 'right':
        left += width * (1 - ratio);
      case 'left': // tslint:disable-line no-switch-case-fall-through
        width *= ratio;
        break;
      case 'bottom':
        top += height * (1 - ratio);
      case 'top': // tslint:disable-line no-switch-case-fall-through
        height *= ratio;
        break;
      case 'after-tab':
        left += width - 15;
        width = 30;
        break;
      case 'before-tab':
        left -= 15;
        width = 30;
        break;
    }

    this.setState({dropRect: {left, top, width, height, element, source, direction}});
  }

  /** @ignore */
  private columnCache: {root: BoxData, options: SideColumns, states: LayoutBase['columns'], views: Map<BoxData | PanelData, Columns.ColumnView>};

  private getColumnViews(layout: LayoutData) {
    const {sideColumns: options} = this.props;
    if (!options) return;
    const cache = this.columnCache;
    if (cache?.root === layout.dockbox && cache.options === options && cache.states === layout.columns) return cache.views;
    const views = Columns.getColumnViews(layout, options, cache?.views);
    this.columnCache = {root: layout.dockbox, options, states: layout.columns, views};
    return views;
  }

  /** @ignore */
  render(): React.ReactNode {
    // clear tempLayout
    this.tempLayout = null;

    let {style, maximizeTo, sideColumns} = this.props;
    let {layout, dropRect, floatAnchorRect} = this.state;
    const columns = this.getColumnViews(layout);
    const paddingLeft = columns?.get(layout.dockbox.children[0])?.collapsed ? 0 : sideColumns?.left?.padding;
    const paddingRight = columns?.get(layout.dockbox.children.at(-1))?.collapsed ? 0 : sideColumns?.right?.padding;
    let dropRectStyle: React.CSSProperties = floatAnchorRect ? {...floatAnchorRect, display: 'block', transition: 'none'} : undefined;
    if (dropRect) {
      let {element, direction, ...rect} = dropRect;
      dropRectStyle = {...rect, display: 'block'};
      if (direction === 'float') {
        dropRectStyle.transition = 'none';
      }
    }
    let maximize: React.ReactNode;
    // if (layout.maxbox && layout.maxbox.children.length === 1) {
    if (maximizeTo) {
      if (typeof maximizeTo === 'string') {
        maximizeTo = document.getElementById(maximizeTo);
      }
      maximize = ReactDOM.createPortal(
        <MaxBox boxData={layout.maxbox}/>,
        maximizeTo
      );
    } else {
      maximize = <MaxBox boxData={layout.maxbox}/>;
    }
    // }

    let portals: React.ReactPortal[] = [];
    for (let [key, cache] of this._caches) {
      if (cache.portal) {
        portals.push(cache.portal);
      }
    }

    return (
      <div ref={this.getRef} className="dock-layout" style={style}>
        <DockContextProvider value={this}>
          <DockBox size={1} boxData={layout.dockbox} columns={columns} paddingLeft={paddingLeft} paddingRight={paddingRight}/>
          <FloatBox boxData={layout.floatbox}/>
          <WindowBox boxData={layout.windowbox}/>
          {maximize}
          {portals}
        </DockContextProvider>
        <div className="dock-drop-indicator" style={dropRectStyle}/>
      </div>
    );
  }

  /** @ignore */
  _onWindowResize: any = debounce(() => {
    let layout = this.getLayout();

    if (this._ref) {
      let newLayout = Algorithm.fixFloatPanelPos(layout, this._ref.offsetWidth, this._ref.offsetHeight);
      if (layout !== newLayout) {
        newLayout = Algorithm.fixLayoutData(newLayout, this.props.groups); // panel parent might need a fix
        this.changeLayout(newLayout, null, 'move');
      }
    }
  }, 200);

  /** @ignore */
  _resizeObserver: ResizeObserver;


  /** @ignore */
  panelToFocus: string;

  /** @ignore */
  componentDidMount() {
    this._isMounted = true;
    DragManager.addDragStateListener(this.onDragStateChange);
    globalThis.addEventListener?.('resize', this._onWindowResize);
    if (typeof ResizeObserver !== 'undefined') {
      this._resizeObserver = new ResizeObserver(this._onWindowResize);
      this._resizeObserver.observe(this._ref);
    }
  }

  /** @ignore
   * move focus to panelToFocus
   */
  componentDidUpdate(prevProps: Readonly<LayoutProps>, prevState: Readonly<LayoutState>, snapshot?: any) {
    const {layout} = this.props;
    const propWasReplaced = layout !== prevProps.layout;
    if (propWasReplaced && layout && layout !== this._lastProposal) {
      // An external controlled layout replace invalidates reopen state.
      this.discardPendingReopen(true);
    }
    if (!layout) {
      // Uncontrolled removals are applied synchronously.
      this.commitCloseRecords();
    } else if (layout === this._lastProposal) {
      // The owner adopted the proposed layout: removals really happened.
      this.commitCloseRecords();
    } else {
      // Rejected removals never enter the history.
      this._pendingCloses = [];
    }
    // Resolve a pending controlled reopen proposal against this update. The
    // owner rejects by not adopting the proposed layout in the same update.
    const proposal = this._pendingProposal;
    if (proposal) {
      this._pendingProposal = null;
      if (layout === this._lastProposal) {
        // Accepted: consume the record only after the owner adopts the layout.
        if (!this.consumeClosedRecord(proposal.record)) {
          this.settleRequest(proposal.request, 'stale');
        } else {
          this.settleRequest(proposal.request, 'restored');
        }
      } else {
        // Rejected in this same update; the record remains retryable.
        this.settleRequest(proposal.request, 'unavailable');
      }
    }
    if (this.panelToFocus) {
      let panel = this._ref.querySelector(`.dock-panel[data-dockid="${this.panelToFocus}"]`) as HTMLElement;
      if (panel && !panel.contains(this._ref.ownerDocument.activeElement)) {
        (panel.querySelector('.dock-bar') as HTMLElement)?.focus();
      }
      this.panelToFocus = null;
    }
  }

  /** @ignore */
  componentWillUnmount(): void {
    this._resizeObserver?.disconnect();
    globalThis.removeEventListener?.('resize', this._onWindowResize);
    DragManager.removeDragStateListener(this.onDragStateChange);
    this._onWindowResize.cancel();
    this.discardPendingReopen(true);
    this._isMounted = false;
  }

  /** @ignore
   * layout state doesn't change instantly after setState, use this to make sure the correct layout is
   */
  tempLayout: LayoutData;

  /**
   * Replace the runtime layout without calling `onLayoutChange`.
   * Use {@link loadLayout} for saved layouts.
   * @param layout Resolved runtime layout with parent links and tab definitions.
   */
  setLayout(layout: LayoutData) {
    this.tempLayout = layout;
    this.setState({layout});
  }

  /** Return the current runtime layout, including tab content and parent links. */
  getLayout() {
    return this.tempLayout || this.state.layout;
  }

  /** @ignore
   * change layout
   */
  changeLayout(layoutData: LayoutData, currentTabId: string, direction: DropDirection, silent: boolean = false) {
    let {layout, onLayoutChange} = this.props;
    let savedLayout: LayoutBase;
    if (onLayoutChange) {
      savedLayout = Serializer.saveLayoutData(layoutData, this.props.saveTab, this.props.afterPanelSaved);
      layoutData.loadedFrom = savedLayout;
      this._lastProposal = savedLayout;
      onLayoutChange(savedLayout, currentTabId, direction);
      if (layout) {
        // if layout prop is defined, we need to force an update to make sure it's either updated or reverted back
        this.forceUpdate();
      }
    }
    if (!layout && !silent) {
      // uncontrolled layout when Props.layout is not defined
      this.setLayout(layoutData);
    }
  }

  /** @ignore
   * some layout change were handled by component silently
   * but they should still call this function to trigger onLayoutChange
   */
  onSilentChange(currentTabId: string = null, direction?: DropDirection) {
    let {onLayoutChange} = this.props;
    if (onLayoutChange) {
      let layout = this.getLayout();
      this.changeLayout(layout, currentTabId, direction, true);
    }
  }

  // public api

  /**
   * Save layout positions and column state, with tabs serialized by {@link LayoutProps.saveTab}.
   * @returns Layout data suitable for `loadLayout` or the controlled `layout` prop.
   */
  saveLayout(): LayoutBase {
    return Serializer.saveLayoutData(this.getLayout(), this.props.saveTab, this.props.afterPanelSaved);
  }

  /**
   * Restore a saved layout, resolving tabs through `tabs`, `loadTab` or `defaultLayout`.
   * Does not call {@link LayoutProps.onLayoutChange}.
   * @param savedLayout Previously saved or application-provided layout.
   */
  loadLayout(savedLayout: LayoutBase) {
    // Replacing the layout invalidates any pending reopen and clears history.
    this.discardPendingReopen(true);
    this._pendingProposal = null;
    this.setLayout(DockLayout.loadLayoutData(savedLayout, this.props, this._ref.offsetWidth, this._ref.offsetHeight, this.state.tabDefinitions));
  }

  /** @ignore */
  static loadLayoutData(
    savedLayout: LayoutBase,
    props: LayoutProps,
    width = 0,
    height = 0,
    tabDefinitions = Serializer.createTabCache(props.tabs)
  ): LayoutData {
    let {defaultLayout, loadTab, afterPanelLoaded, groups} = props;
    let layout = Serializer.loadLayoutData(
      savedLayout,
      defaultLayout,
      loadTab,
      afterPanelLoaded,
      tabDefinitions
    );
    layout = Algorithm.fixFloatPanelPos(layout, width, height);
    layout = Algorithm.fixLayoutData(layout, groups);
    layout.loadedFrom = savedLayout;
    return layout;
  }

  /** @ignore */
  static getDerivedStateFromProps(props: LayoutProps, state: LayoutState) {
    let {layout: layoutToLoad} = props;
    let {layout: currentLayout} = state;
    let tabDefinitions = props.tabs === state.tabs ? state.tabDefinitions : Serializer.createTabCache(props.tabs);
    if (layoutToLoad && layoutToLoad !== currentLayout.loadedFrom) {
      // auto reload on layout prop change
      return {
        layout: DockLayout.loadLayoutData(layoutToLoad, props, 0, 0, tabDefinitions),
        tabs: props.tabs,
        tabDefinitions,
      };
    }
    if (props.tabs !== state.tabs) {
      let layout = Algorithm.updateLayoutTabs(currentLayout, tabDefinitions, state.tabDefinitions, props.groups);
      return {layout, tabs: props.tabs, tabDefinitions};
    }
    return null;
  }
}
